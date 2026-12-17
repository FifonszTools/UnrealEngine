// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Cadence/CadenceInputSubsystem.h"

#include "CadenceLog.h"
#include "CadenceMemory.h"
#include "Cadence/CadenceClientManager.h"
#include "Cadence/CadenceInputMerge.h"
#include "Cadence/CadenceInputPerPart.h"
#include "Cadence/CadenceInputWeigh.h"
#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceSubStepInput.h"
#include "Cadence/CadenceSubsystem.h"
#include "CadencePlayerInput.h"
#include "InputAction.h"
#include "InputTriggers.h"
#include "EnhancedInputComponent.h"
#include "Engine/InputDelegateBinding.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/PlayerState.h"
#include "GameFramework/GameStateBase.h"
#include "GameFramework/Pawn.h"
#include "Engine/World.h"
#include "Engine/Engine.h"
#include "HAL/IConsoleManager.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/UObjectGlobals.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(CadenceInputSubsystem)

namespace
{
	/** Counters must exclude idle entries to avoid reporting thousands of false failures when nothing is wrong. */
	static bool IsEntryActive(const FCadenceInputEntry& Entry)
	{
		return Entry.TriggerEventMask != ETriggerEvent::None || Entry.Value.IsNonZero();
	}

	/** In the action asset's value type, as the receiver sanitises it to: a window carries one value type for all its entries. */
	static FCadenceNetInputEntry MakeNetEntry(uint64 Frame, const FCadenceInputEntry& Entry, const UInputAction& Action)
	{
		FCadenceNetInputEntry Net;
		Net.Frame = static_cast<uint32>(Frame);
		Net.Value = FInputActionValue(Action.ValueType, Entry.Value.Get<FVector>()).Get<FVector>();
		Net.ValueType = static_cast<uint8>(Action.ValueType);
		Net.TriggerEventMask = static_cast<uint8>(Entry.TriggerEventMask);
		Net.ElapsedProcessedTime = Entry.ElapsedProcessedTime;
		Net.ElapsedTriggeredTime = Entry.ElapsedTriggeredTime;
		/** Sub-step input: empty unless cadence.VariableFrame.SubStepInput filled them. */
		Net.SubStepFraction = CadenceSubStepEncodeFraction(Entry.SubStepFraction);
		for (const FCadenceInputEntry::FSubStepPart& Part : Entry.SubStepParts)
		{
			Net.SubStepPartFractions.Add(CadenceSubStepEncodeFraction(Part.Fraction));
			Net.SubStepPartValues.Add(FInputActionValue(Action.ValueType, Part.Value).Get<FVector>());
		}
		return Net;
	}

	static FCadenceInputEntry MakeBufferEntry(const FCadenceNetInputEntry& Net)
	{
		FCadenceInputEntry Entry;
		Entry.Value = FInputActionValue(static_cast<EInputActionValueType>(Net.ValueType), Net.Value);
		Entry.TriggerEventMask = static_cast<ETriggerEvent>(Net.TriggerEventMask);
		Entry.ElapsedProcessedTime = Net.ElapsedProcessedTime;
		Entry.ElapsedTriggeredTime = Net.ElapsedTriggeredTime;
		Entry.SubStepFraction = CadenceSubStepDecodeFraction(Net.SubStepFraction);
		const int32 NumParts = FMath::Min3(Net.SubStepPartFractions.Num(), Net.SubStepPartValues.Num(), UE::Cadence::MaxSubStepPartsPerEntry);
		for (int32 Part = 0; Part < NumParts; ++Part)
		{
			Entry.SubStepParts.Add({ CadenceSubStepDecodeFraction(Net.SubStepPartFractions[Part]), Net.SubStepPartValues[Part] });
		}
		return Entry;
	}

	/** Events that describe a held state and may be held forward. */
	const ETriggerEvent LevelEvents = ETriggerEvent::Triggered | ETriggerEvent::Ongoing;

	/** Events that end an activation. */
	const ETriggerEvent EndEvents = ETriggerEvent::Completed | ETriggerEvent::Canceled;

	/** Events that happen once, on their exact frame. */
	const ETriggerEvent EdgeEvents = ETriggerEvent::Started | ETriggerEvent::Completed | ETriggerEvent::Canceled;

	const ETriggerEvent AllTriggerEvents = LevelEvents | EdgeEvents;

	/** EI's declared event order, the order stock dispatch fires a frame's events in. */
	const ETriggerEvent FiringOrder[] = {
		ETriggerEvent::Started,
		ETriggerEvent::Ongoing,
		ETriggerEvent::Triggered,
		ETriggerEvent::Canceled,
		ETriggerEvent::Completed,
	};

	static FCadenceInputEntry MakeIdleEntry(const UInputAction* Action)
	{
		FCadenceInputEntry Entry;
		Entry.Value = FInputActionValue(Action ? Action->ValueType : EInputActionValueType::Boolean, FVector::ZeroVector);
		return Entry;
	}

	/** The entry as the owner stamped it, its event kept so the owner finds the record, with no level and marked as a release the server made up: what a rejected input amounts to on the server. */
	static FVerseReplicatedInputEntry MakeRejectedVerseEntry(const FVerseReplicatedInputEntry& Like)
	{
		FVerseReplicatedInputEntry Rejected = Like;
		Rejected.InputValue = FVector::ZeroVector;
		Rejected.ForwardFlags |= static_cast<uint8>(EVerseForwardedInputFlags::SilentRelease);
		return Rejected;
	}

	/** Whether an entry leaves no level from its instant on: it ended the activation, or it holds no level. */
	static bool EntryEndsLevel(const FCadenceInputEntry& Entry)
	{
		return EnumHasAnyFlags(Entry.TriggerEventMask, ETriggerEvent::Completed | ETriggerEvent::Canceled) || !EnumHasAnyFlags(Entry.TriggerEventMask, ETriggerEvent::Triggered | ETriggerEvent::Ongoing);
	}

	/** The state an entry leaves the action in, which is what a frame without its own entry holds: idle once the frame completed or canceled, else its value and level events; never an edge. */
	static FCadenceInputEntry MakeHeldEntry(const FCadenceInputEntry& Source)
	{
		FCadenceInputEntry Held = Source;
		if (EnumHasAnyFlags(Source.TriggerEventMask, ETriggerEvent::Completed | ETriggerEvent::Canceled))
		{
			Held.Value = FInputActionValue(Source.Value.GetValueType(), FVector::ZeroVector);
			Held.TriggerEventMask = ETriggerEvent::None;
			Held.ElapsedProcessedTime = 0.0f;
			Held.ElapsedTriggeredTime = 0.0f;
			return Held;
		}
		Held.TriggerEventMask = Source.TriggerEventMask & LevelEvents;
		return Held;
	}

	/** Folds a later stamp's late entry into an earlier one kept for the same frame: the edges of both fire, and the level is what the later one leaves the action in. */
	static void MergeLaterOwnerEntry(FCadenceInputEntry& Into, const FCadenceInputEntry& Later)
	{
		if (EnumHasAnyFlags(Later.TriggerEventMask, EndEvents))
		{
			/** Ends released: a press before it keeps its value, as a tap inside one step does. */
			CadenceMergeInputEntry(Into, Later, /*bCumulative*/ false);
		}
		else if (EnumHasAnyFlags(Later.TriggerEventMask, ETriggerEvent::Started | LevelEvents))
		{
			/** Ends held: an end before it is not the last word, and fired after the press in one frame it would leave the action released. */
			Into.TriggerEventMask = (Into.TriggerEventMask & ~EndEvents) | Later.TriggerEventMask;
			Into.Value = Later.Value;
			Into.ElapsedProcessedTime = Later.ElapsedProcessedTime;
			Into.ElapsedTriggeredTime = Later.ElapsedTriggeredTime;
		}
		else
		{
			/** An idle frame: whatever level was kept has ended by it. */
			Into.TriggerEventMask &= ~LevelEvents;
			Into.Value = FInputActionValue(Into.Value.GetValueType(), FVector::ZeroVector);
		}
	}

	/** Whether a later late entry starts the action again after the kept one ended it: one frame fires each edge once and its end last, so the two need a frame each. */
	static bool NeedsOwnFrameAfter(const FCadenceInputEntry& Kept, const FCadenceInputEntry& Later)
	{
		return EnumHasAnyFlags(Kept.TriggerEventMask, EndEvents) && EnumHasAnyFlags(Later.TriggerEventMask, ETriggerEvent::Started);
	}

	/** cadence.Input.CumulativeActions parsed once per change: IsCumulativeAction runs per action every frame. */
	TSet<FName> GCadenceCumulativeActionNames;

	FString GCadenceInputCumulativeActions;
	FAutoConsoleVariableRef CVarCadenceInputCumulativeActions(
		TEXT("cadence.Input.CumulativeActions"),
		GCadenceInputCumulativeActions,
		TEXT("Comma-separated input action names (e.g. IA_CursorMove) whose value is an amount per frame, like mouse movement,\n")
		TEXT("rather than a level. The frames sharing a physics step send the sum of their values instead of the last one, and\n")
		TEXT("a step without its own entry applies nothing instead of holding the previous value forward."),
		FConsoleVariableDelegate::CreateLambda([](IConsoleVariable* Variable)
		{
			GCadenceCumulativeActionNames = CadenceParseActionNames(Variable->GetString());
		}));

	/** An ini value lands before the change callback is attached; the engine calls sinks once ini settings are in. */
	FAutoConsoleVariableSink CVarCadenceInputCumulativeActionsSink(FConsoleCommandDelegate::CreateLambda([]()
	{
		GCadenceCumulativeActionNames = CadenceParseActionNames(GCadenceInputCumulativeActions);
	}));

	/** An action whose frames each add an amount (mouse): a step's frames sum and a missing step applies nothing. */
	static bool IsCumulativeAction(const UInputAction* Action)
	{
		return Action != nullptr && GCadenceCumulativeActionNames.Contains(Action->GetFName());
	}

	/** "Name:Magnitude,Name:Magnitude" into a map; a part without a positive magnitude is skipped. */
	static TMap<FName, float> CadenceParseActionMagnitudes(const FString& Text)
	{
		TMap<FName, float> Magnitudes;
		TArray<FString> Parts;
		Text.ParseIntoArray(Parts, TEXT(","), true);
		for (FString& Part : Parts)
		{
			FString Name;
			FString Magnitude;
			if (Part.TrimStartAndEnd().Split(TEXT(":"), &Name, &Magnitude))
			{
				const float Bound = FCString::Atof(*Magnitude.TrimStartAndEnd());
				if (!Name.TrimStartAndEnd().IsEmpty() && Bound > 0.0f)
				{
					Magnitudes.Add(FName(*Name.TrimStartAndEnd()), Bound);
				}
			}
		}
		return Magnitudes;
	}

	/** cadence.Input.ActionMaxMagnitude parsed once per change: looked up per received entry. */
	TMap<FName, float> GCadenceActionMaxMagnitudes;

	FString GCadenceInputActionMaxMagnitude;
	FAutoConsoleVariableRef CVarCadenceInputActionMaxMagnitude(
		TEXT("cadence.Input.ActionMaxMagnitude"),
		GCadenceInputActionMaxMagnitude,
		TEXT("Server: comma-separated Name:Magnitude pairs (e.g. IA_Move:1.0,IA_Look:50) bounding each axis of a client's\n")
		TEXT("entry for that action, level or cumulative, in place of cadence.Input.MaxAxisMagnitude and MaxCumulativeAxisMagnitude."),
		FConsoleVariableDelegate::CreateLambda([](IConsoleVariable* Variable)
		{
			GCadenceActionMaxMagnitudes = CadenceParseActionMagnitudes(Variable->GetString());
		}));

	FAutoConsoleVariableSink CVarCadenceInputActionMaxMagnitudeSink(FConsoleCommandDelegate::CreateLambda([]()
	{
		GCadenceActionMaxMagnitudes = CadenceParseActionMagnitudes(GCadenceInputActionMaxMagnitude);
	}));

	/** The per-action bound of cadence.Input.ActionMaxMagnitude, 0 when the action has none. */
	static double ActionMaxMagnitude(const UInputAction* Action)
	{
		const float* Bound = Action != nullptr ? GCadenceActionMaxMagnitudes.Find(Action->GetFName()) : nullptr;
		return Bound != nullptr ? static_cast<double>(*Bound) : 0.0;
	}
}

namespace
{
	float GCadenceInputLevelTolerance = 0.01f;
	FAutoConsoleVariableRef CVarCadenceInputLevelTolerance(
		TEXT("cadence.Input.LevelTolerance"),
		GCadenceInputLevelTolerance,
		TEXT("Per-component tolerance when comparing an axis action's value against a prediction (observer input\n")
		TEXT("mispredict, owner echo). Boolean actions compare on/off exactly. Only level state is compared (value and\n")
		TEXT("Triggered/Ongoing); Started/Completed/Canceled differences never trigger a resim."),
		ECVF_Default);

	float GCadenceInputMaxAxisMagnitude = 1000.0f;
	FAutoConsoleVariableRef CVarCadenceInputMaxAxisMagnitude(
		TEXT("cadence.Input.MaxAxisMagnitude"),
		GCadenceInputMaxAxisMagnitude,
		TEXT("SERVER: received axis input is clamped to +/- this per component (boolean actions are forced to 0/1).\n")
		TEXT("A sanity bound against absurd or hostile values, not a gameplay clamp: mouse-look actions carry per-frame\n")
		TEXT("deltas well above 1, so a tight default would break them. Per-action limits belong in\n")
		TEXT("UCadenceInputSubsystem::ValidateServerInputHook. <= 0 disables the clamp."),
		ECVF_Default);

	float GCadenceInputMaxCumulativeAxisMagnitude = 10000.0f;
	FAutoConsoleVariableRef CVarCadenceInputMaxCumulativeAxisMagnitude(
		TEXT("cadence.Input.MaxCumulativeAxisMagnitude"),
		GCadenceInputMaxCumulativeAxisMagnitude,
		TEXT("SERVER: cadence.Input.MaxAxisMagnitude for actions listed in cadence.Input.CumulativeActions, whose received value is\n")
		TEXT("the sum of every client frame in one physics step rather than one frame's value, so it is sized for a step.\n")
		TEXT("<= 0 disables the clamp."),
		ECVF_Default);

	float GCadenceInputMaxElapsedSeconds = 3600.0f;
	FAutoConsoleVariableRef CVarCadenceInputMaxElapsedSeconds(
		TEXT("cadence.Input.MaxElapsedSeconds"),
		GCadenceInputMaxElapsedSeconds,
		TEXT("SERVER: a received entry's elapsed processed time is clamped to this many seconds, so a hold past it keeps\n")
		TEXT("arriving, its release included (negative or non-finite elapsed times are always dropped). <= 0 disables the upper bound."),
		ECVF_Default);

	/** A cumulative action's step bound: its own from cadence.Input.ActionMaxMagnitude, else cadence.Input.MaxCumulativeAxisMagnitude; <= 0 is none. */
	static double CumulativeStepBound(const UInputAction* Action)
	{
		const double PerAction = ActionMaxMagnitude(Action);
		return PerAction > 0.0 ? PerAction : GCadenceInputMaxCumulativeAxisMagnitude;
	}

	/** Value cut per axis to what MaxAxis leaves after the magnitudes already used, which grow by what was taken. */
	static FVector TakeCumulativeBudget(FVector& InOutUsed, const FVector& Value, double MaxAxis)
	{
		if (MaxAxis <= 0.0)
		{
			return Value;
		}
		const FVector Budget = (FVector(MaxAxis) - InOutUsed).ComponentMax(FVector::ZeroVector);
		const FVector Taken(FMath::Clamp(Value.X, -Budget.X, Budget.X), FMath::Clamp(Value.Y, -Budget.Y, Budget.Y), FMath::Clamp(Value.Z, -Budget.Z, Budget.Z));
		InOutUsed += Taken.GetAbs();
		return Taken;
	}

	// TODO: temporary until VerseInput's input_events reads a logic action as Enhanced Input does (any non-zero value is true). A Boolean then needs only two levels, and this switch and its 0.5 level go.
	int32 GCadenceInputBooleanThreeLevels = 1;
	FAutoConsoleVariableRef CVarCadenceInputBooleanThreeLevels(
		TEXT("cadence.Input.BooleanThreeLevels"),
		GCadenceInputBooleanThreeLevels,
		TEXT("1: a Boolean action keeps three levels, 0 not held, 0.5 held at half or below and 1 held above half, so the server's input_events\n")
		TEXT("reads a light press as the owner's did (Verse reads a logic action as true above 0.5). 0: any non-zero Boolean is 1, as before.\n")
		TEXT("Set it the same on client and server: an owner at 1 under a server at 0 corrects every frame of a light press."),
		ECVF_Default);

	/** Level state equality with the per-value-type tolerance: edges and elapsed times are ignored. */
	static bool IsSameInputLevel(const FCadenceInputEntry& A, const FCadenceInputEntry& B)
	{
		const ETriggerEvent LevelA = A.TriggerEventMask & LevelEvents;
		if (LevelA != (B.TriggerEventMask & LevelEvents))
		{
			return false;
		}

		/** Nothing held: only edge handlers saw the value. */
		if (LevelA == ETriggerEvent::None)
		{
			return true;
		}

		if (A.Value.GetValueType() == EInputActionValueType::Boolean)
		{
			return UCadenceInputSubsystem::GetBooleanLevel(A.Value.Get<FVector>()) == UCadenceInputSubsystem::GetBooleanLevel(B.Value.Get<FVector>());
		}
		return A.Value.Get<FVector>().Equals(B.Value.Get<FVector>(), FMath::Max(GCadenceInputLevelTolerance, 0.0f));
	}

	int32 GCadenceInputEnable = 1;
	FAutoConsoleVariableRef CVarCadenceInputEnable(
		TEXT("cadence.Input.Enable"),
		GCadenceInputEnable,
		TEXT("Cadence input capture, replication and apply. On by default, so enabling cadence.Enable is enough; set\n")
		TEXT("0 to opt out. Every path this gates runs only while Cadence drives the world, so with cadence.Enable 0\n")
		TEXT("nothing is captured, sent, applied or re-fired and Enhanced Input behaves exactly as stock."),
		ECVF_Default);

	int32 GCadenceDebugLogInput = 0;
	FAutoConsoleVariableRef CVarCadenceDebugLogInput(
		TEXT("cadence.Debug.LogInput"),
		GCadenceDebugLogInput,
		TEXT("When non-zero, logs the per-frame LOCAL capture and C->S send: each active action's value and trigger\n")
		TEXT("event mask, the local frame it was captured at, and the server frame it was tagged with.\n")
		TEXT("On the server it logs each active input batch received, with its server frame and lead, and each batch or entry rejected."),
		ECVF_Default);

	int32 GCadenceInputReplicationWindow = 4;
	FAutoConsoleVariableRef CVarCadenceInputReplicationWindow(
		TEXT("cadence.Input.ReplicationWindow"),
		GCadenceInputReplicationWindow,
		TEXT("How many recent sim frames of input each action re-sends per Cadence frame (redundancy so a dropped\n")
		TEXT("unreliable packet self-heals). Sizes both the C->S send window and the S->C fan-out window.\n")
		TEXT("Larger = more resilient to loss, more bandwidth."),
		ECVF_Default);

	int32 GCadenceDebugDropInputPercent = 0;
	FAutoConsoleVariableRef CVarCadenceDebugDropInputPercent(
		TEXT("cadence.Debug.DropInputPercent"),
		GCadenceDebugDropInputPercent,
		TEXT("CLIENT dev override: drop this percentage of outgoing C->S input sends, as an unreliable RPC lost in\n")
		TEXT("transit would be. Makes the redundancy window testable - each send carries\n")
		TEXT("cadence.Input.ReplicationWindow frames, so a single drop should be invisible and only a run of them\n")
		TEXT("should starve the server (watch starvedServerFrames in cadence.Input.DumpState). 0 = off.\n")
		TEXT("Pairs with cadence.Debug.FanOutHoldbackFrames on the server side."),
		ECVF_Cheat);

	int32 GCadenceDebugLogServerInput = 0;
	FAutoConsoleVariableRef CVarCadenceDebugLogServerInput(
		TEXT("cadence.Debug.LogServerInput"),
		GCadenceDebugLogServerInput,
		TEXT("When non-zero (server), logs each server-side Enhanced Input action fired from the replicated buffer:\n")
		TEXT("the action, trigger event, value, fired-delegate count, and sim frame. Confirms the client's input\n")
		TEXT("drives the same Enhanced Input bindings server-side, frame-aligned."),
		ECVF_Default);

#if !UE_BUILD_SHIPPING
	int32 GCadenceDebugCheckOwnerRaises = 0;
	FAutoConsoleVariableRef CVarCadenceDebugCheckOwnerRaises(
		TEXT("cadence.Debug.CheckOwnerRaises"),
		GCadenceDebugCheckOwnerRaises,
		TEXT("When non-zero (server), compares what Cadence raises of each player's own Verse input with what\n")
		TEXT("the server accepted of it, per action and server step, and warns once per action and kind of mismatch: the number of presses,\n")
		TEXT("a value the owner never sent, a release's hold time, or a cumulative amount. Not in Shipping builds."),
		ECVF_Default);
#endif

	int32 GCadenceInputReplicateToSimProxies = 1;
	FAutoConsoleVariableRef CVarCadenceInputReplicateToSimProxies(
		TEXT("cadence.Input.ReplicateToSimProxies"),
		GCadenceInputReplicateToSimProxies,
		TEXT("Server: fan what was APPLIED for each player (explicit idle included) back out to every connection (S->C)\n")
		TEXT("for sim-proxy prediction and the owning client's echo, plus a per-player heartbeat of the newest processed\n")
		TEXT("frame. 0 disables the fan-out and the heartbeat (C->S + server-apply still run)."),
		ECVF_Default);

	int32 GCadenceInputForwardOnAccept = 0;
	FAutoConsoleVariableRef CVarCadenceInputForwardOnAccept(
		TEXT("cadence.Input.ForwardOnAccept"),
		GCadenceInputForwardOnAccept,
		TEXT("Server: 1 = a Cadence-recorded entry is forwarded to the other clients once its step is complete, with the owner's frame and step\n")
		TEXT("fraction and before this server applies it; the per-frame fan-out of applied input then reaches only the owner, as its echo, unless\n")
		TEXT("the server ran something other than what the owner sent. 0 (default) = the applied input is fanned out to every client after each\n")
		TEXT("server frame. Off until the proxies' late-edge handling no longer relies on the applied window's batching: on, a proxy's steady\n")
		TEXT("motion improves under independent frame times, but one-step taps and releases are corrected by more. Set it on the server and the clients."),
		ECVF_Default);

	int32 GCadenceInputResimOnRemoteMispredict = 1;
	FAutoConsoleVariableRef CVarCadenceInputResimOnRemoteMispredict(
		TEXT("cadence.Input.ResimOnRemoteMispredict"),
		GCadenceInputResimOnRemoteMispredict,
		TEXT("Client: 1 (default) = when another player's real input differs from the level the forward pass held for it, queue a resim of what that\n")
		TEXT("player drives from the mispredicted frame. 0 leaves those mispredictions to the server's state corrections. A plain\n")
		TEXT("setting: no budget and no heuristic turns it on or off."),
		ECVF_Default);

	int32 GCadenceInputResimOnLatePress = 1;
	FAutoConsoleVariableRef CVarCadenceInputResimOnLatePress(
		TEXT("cadence.Input.ResimOnLatePress"),
		GCadenceInputResimOnLatePress,
		TEXT("Client, with cadence.Input.ResimOnRemoteMispredict. 1 (default) = another player's button start that arrives for a frame the forward pass\n")
		TEXT("raised no start in queues a resim from that frame, as a level it mispredicted does: the resim raises the start at its own frame, so\n")
		TEXT("every state captured since holds what it did, and a button's resim begins at or before its first instant in the step. 0 = such a start\n")
		TEXT("is carried and raised by the next forward frame, as before: a resim over its frame raises it and takes it out of the carry,\n")
		TEXT("and one that rewinds to a later frame loses it."),
		ECVF_Default);

	int32 GCadenceInputMaxHeldForwardFrames = 8;
	FAutoConsoleVariableRef CVarCadenceInputMaxHeldForwardFrames(
		TEXT("cadence.Input.MaxHeldForwardFrames"),
		GCadenceInputMaxHeldForwardFrames,
		TEXT("SERVER APPLY ONLY. How many fixed frames a client's last received input may be held forward when the input\n")
		TEXT("for the current frame has not arrived. Past this the frame is treated as having no input, so a held key\n")
		TEXT("releases instead of repeating for the whole ring depth. Should cover the expected jitter spike at the\n")
		TEXT("configured buffer target. -1 disables the bound. Only the level (value, Triggered/Ongoing) is held; an\n")
		TEXT("edge that arrives after its frame was applied is carried to the next applied frame if it is at most this\n")
		TEXT("many frames late.\n")
		TEXT("\n")
		TEXT("Does NOT apply to sim proxies, which hold forward without limit. Their ring is keyed in the server frame\n")
		TEXT("domain, so the frame they ask for is one the server has not reached yet and the requested-minus-found\n")
		TEXT("difference is permanently the tick offset plus fan-out latency rather than staleness - bounding it made\n")
		TEXT("proxies stand still on forward frames while resim frames still worked. See ECadenceInputExtrapolation."),
		ECVF_Default);

	int32 GCadenceInputApplyLateInput = 1;
	FAutoConsoleVariableRef CVarCadenceInputApplyLateInput(
		TEXT("cadence.Input.ApplyLateInput"),
		GCadenceInputApplyLateInput,
		TEXT("Server: 1 (default) = an entry that arrives more than cadence.Input.MaxHeldForwardFrames after its frame was applied, and is the\n")
		TEXT("newest the player sent for that action, is applied with the next frame, its level and the edges not yet fired: a stick released, a\n")
		TEXT("button tapped or a press made inside a client hitch still reaches the game, late. Newer late entries behind it are applied the same\n")
		TEXT("way until the player's input arrives in time again, so its level is not held over them. Where the next frame has an entry of its\n")
		TEXT("own, that entry's level stands and the late edges join it.\n")
		TEXT("An entry that brings no new edge and the level the server already ran at its frame is not applied again: the server's held level\n")
		TEXT("guessed it, or the owner is sending back the level the server's echo corrected its record to.\n")
		TEXT("0 = a late entry's level is never applied, and its edges are dropped past MaxHeldForwardFrames, so a release inside a long client\n")
		TEXT("frame never ends what the player held. Either way an entry at most MaxHeldForwardFrames late with no late input applied before it\n")
		TEXT("has its edges carried and its level left to the level held forward, an entry older than a newer one that already arrived keeps the\n")
		TEXT("old rule, and cumulative actions (cadence.Input.CumulativeActions) are not applied late.\n")
		TEXT("Also with 1: a player's first input counts as late against the server's own last applied frame, for Cadence input and for input a\n")
		TEXT("component raises through Cadence (Verse input) alike: Cadence input past the bound is applied with the next frame and inside it has\n")
		TEXT("its edges carried, raised input is raised on arrival. With 0 a first input stamped for a frame already run is stored there and its\n")
		TEXT("edges never fire. An action such a component raises for the player is left to that path, which raises its late input on arrival."),
		ECVF_Default);

	FAutoConsoleCommand GCadenceInputDumpStateCommand(
		TEXT("cadence.Input.DumpState"),
		TEXT("Print the Cadence input buffer's counters since the last dump and reset them. All four count only real "
			"events, never idle frames: heldForwardDropped = an ACTIVE input went stale past "
			"cadence.Input.MaxHeldForwardFrames (a held key visibly released); starvedServerFrames = the server had no "
			"input for a frame while that player's last known input was active (the case that costs a snap-back); "
			"reconcileOutOfWindow = a corrected echo mapped outside the local ring window because the tick offset moved; "
			"prunedSources = departed players' rings reclaimed. On a healthy link all four stay at or near zero. "
			"One line per world, so a server and its clients in one process are told apart."),
		FConsoleCommandDelegate::CreateLambda([]()
		{
			if (GEngine == nullptr)
			{
				return;
			}
			for (const FWorldContext& Context : GEngine->GetWorldContexts())
			{
				if (UCadenceInputSubsystem* InputBuffer = Context.World() ? Context.World()->GetSubsystem<UCadenceInputSubsystem>() : nullptr)
				{
					InputBuffer->DumpAndResetDiagnosticCounters();
				}
			}
		}));

	int32 GCadenceInputFilterBySubscription = 1;
	FAutoConsoleVariableRef CVarCadenceInputFilterBySubscription(
		TEXT("cadence.Input.FilterBySubscription"),
		GCadenceInputFilterBySubscription,
		TEXT("Client: send only the input actions the server subscribed this connection to (the actions bound on the\n")
		TEXT("input sinks the server fires, plus UCadenceInputSubsystem::AddServerInputSubscription). 0 sends every\n")
		TEXT("captured action, by object reference where it is not subscribed.\n")
		TEXT("Until the first subscription reaches the client (after join), every action is sent by object reference.\n")
		TEXT("An action the server starts applying later (e.g. bound by a repossession) is not sent until its\n")
		TEXT("subscription arrives, about one property replication round trip."),
		ECVF_Default);

	int32 GCadenceDebugLogSimProxyInput = 0;
	FAutoConsoleVariableRef CVarCadenceDebugLogSimProxyInput(
		TEXT("cadence.Debug.LogSimProxyInput"),
		GCadenceDebugLogSimProxyInput,
		TEXT("When non-zero (client), logs each sim-proxy Enhanced Input action fired from another player's replicated\n")
		TEXT("input: the action, source PlayerId, value, and the newest-landed vs predicted server frame."),
		ECVF_Default);

	int32 GCadenceDebugLogReconcile = 0;
	FAutoConsoleVariableRef CVarCadenceDebugLogReconcile(
		TEXT("cadence.Debug.LogReconcile"),
		GCadenceDebugLogReconcile,
		TEXT("When non-zero (client), logs autonomous-proxy reconcile events: local predicted vs server-corrected\n")
		TEXT("input at the matching local frame, and whether the server value was adopted."),
		ECVF_Default);

	int32 GCadenceDebugLogResimInput = 0;
	FAutoConsoleVariableRef CVarCadenceDebugLogResimInput(
		TEXT("cadence.Debug.LogResimInput"),
		GCadenceDebugLogResimInput,
		TEXT("When non-zero (client), logs each Enhanced Input action re-fired during a Cadence game-thread resim: the\n")
		TEXT("action, source PlayerId, role, value, the replayed frame, and the frame the applied entry came from."),
		ECVF_Default);

	int32 GCadenceDebugForceInputCorrection = 0;
	FAutoConsoleVariableRef CVarCadenceDebugForceInputCorrection(
		TEXT("cadence.Debug.ForceInputCorrection"),
		GCadenceDebugForceInputCorrection,
		TEXT("Server-side dev override: halve every received input value at ingest (before it is applied + echoed), so\n")
		TEXT("the owner-echo reconcile can be exercised deterministically without a real server-authority rule. The\n")
		TEXT("owning client should then log [reconcile] ... PATCHED and resim with the halved value."),
		ECVF_Cheat);

	int32 GCadenceInputSimProxyDecayEnable = 1;
	/** Sim-proxy input decay: a held level applied in a resim for a step whose real input has not arrived fades with the age of the input it holds. */
	FAutoConsoleVariableRef CVarCadenceInputSimProxyDecayEnable(
		TEXT("cadence.Input.SimProxyDecay.Enable"),
		GCadenceInputSimProxyDecayEnable,
		TEXT("Client: when a step has no real input yet for a remote player, the newest level held forward is scaled by its age, linearly\n")
		TEXT("from StartScale at age 0 to EndScale at DurationMs; an input from 50 ms earlier with a 100 ms duration is halfway. Axis values\n")
		TEXT("only; buttons hold as they are. Which steps decay is cadence.Input.SimProxyDecay.Model's choice. The server never decays."),
		ECVF_Default);
	float GCadenceInputSimProxyDecayDurationMs = 100.0f;
	FAutoConsoleVariableRef CVarCadenceInputSimProxyDecayDurationMs(
		TEXT("cadence.Input.SimProxyDecay.DurationMs"), GCadenceInputSimProxyDecayDurationMs, TEXT("Milliseconds of age over which a held input decays from StartScale to EndScale."), ECVF_Default);
	float GCadenceInputSimProxyDecayStartScale = 1.0f;
	FAutoConsoleVariableRef CVarCadenceInputSimProxyDecayStartScale(
		TEXT("cadence.Input.SimProxyDecay.StartScale"), GCadenceInputSimProxyDecayStartScale, TEXT("Scale of a held input at age 0."), ECVF_Default);
	float GCadenceInputSimProxyDecayEndScale = 0.0f;
	FAutoConsoleVariableRef CVarCadenceInputSimProxyDecayEndScale(
		TEXT("cadence.Input.SimProxyDecay.EndScale"), GCadenceInputSimProxyDecayEndScale, TEXT("Scale of a held input at DurationMs and beyond."), ECVF_Default);
	int32 GCadenceInputSimProxyDecayModel = 0;
	FAutoConsoleVariableRef CVarCadenceInputSimProxyDecayModel(
		TEXT("cadence.Input.SimProxyDecay.Model"),
		GCadenceInputSimProxyDecayModel,
		TEXT("Client, variable frame: which passes fade a remote player's held level by its age past the instant it is known held through, as Enable describes.\n")
		TEXT("0 (default) = resims only: the forward pass holds the newest level unscaled and a replay fades it past the known instant; with KnownAdvance the two\n")
		TEXT("agree in steady motion, so the proxy keeps an even speed, trails its instant by the fade's deficit over the lead, and a change corrects it by\n")
		TEXT("the fade's share of the lead rather than the whole of it.\n")
		TEXT("1 = the forward pass and resims alike: the forward step adds only the faded level and each server state re-anchors the head by the rest, an\n")
		TEXT("uneven speed at any duration below the lead; a proxy whose stream stops slows to a halt within DurationMs."),
		ECVF_Default);
	int32 GCadenceInputSimProxyDecayKnownAdvance = 1;
	FAutoConsoleVariableRef CVarCadenceInputSimProxyDecayKnownAdvance(
		TEXT("cadence.Input.SimProxyDecay.KnownAdvance"),
		GCadenceInputSimProxyDecayKnownAdvance,
		TEXT("Client, variable frame: between heartbeats the instant a remote player's level is known held through advances with the local head, by at most\n")
		TEXT("KnownAdvanceMaxMs, since a change before it would have been forwarded by now. The fade ages from a steadily moving instant instead of jumping\n")
		TEXT("at each heartbeat, so a replay agrees with the forward pass and the proxy keeps an even speed. 0: the instant moves only when a heartbeat arrives."),
		ECVF_Default);
	float GCadenceInputSimProxyDecayKnownAdvanceMaxMs = 200.0f;
	FAutoConsoleVariableRef CVarCadenceInputSimProxyDecayKnownAdvanceMaxMs(
		TEXT("cadence.Input.SimProxyDecay.KnownAdvanceMaxMs"), GCadenceInputSimProxyDecayKnownAdvanceMaxMs, TEXT("The most the known instant advances past the last arrival that dated it before the fade ages on, the sign of a stalled stream."), ECVF_Default);

	int32 GCadenceInputSimProxyStaleRelease = 1;
	/** Stale release: a remote player's held level that no forward has refreshed for ReleaseSeconds ends once, so a lost release cannot leave a proxy holding. */
	FAutoConsoleVariableRef CVarCadenceInputSimProxyStaleRelease(
		TEXT("cadence.Input.SimProxyStaleRelease.Enable"),
		GCadenceInputSimProxyStaleRelease,
		TEXT("Client: a remote player's held level ends once with a Completed (an axis at zero) when no forward\n")
		TEXT("for it has arrived for verse.input.simproxy.ReleaseSeconds, in the forward pass and in resims alike, and the owner's own release that\n")
		TEXT("arrives later fires nothing. 0: a held input whose release and its repeats were all lost stays held until the next forward for it."),
		ECVF_Default);

	/** The stale release threshold in whole physics steps, so that the forward pass and every resim cut at the same step. */
	struct FHeldLevelSteps
	{
		double StepSeconds = 1.0 / 30.0;
		uint64 Release = TNumericLimits<uint64>::Max();
	};

	static FHeldLevelSteps GetHeldLevelSteps(const UWorld* World)
	{
		/** The simulated proxy CVar, so that a scheduled input ends at the same time as on the VerseInput proxy path; found again while missing, so a lookup made before CadenceInput registered it does not stick. */
		static const IConsoleVariable* ReleaseSeconds = nullptr;
		if (ReleaseSeconds == nullptr)
		{
			ReleaseSeconds = IConsoleManager::Get().FindConsoleVariable(TEXT("verse.input.simproxy.ReleaseSeconds"));
		}

		FHeldLevelSteps Steps;
		const double PhysicsStepSeconds = UCadenceSubsystem::GetPhysicsStepSeconds(World);
		Steps.StepSeconds = PhysicsStepSeconds > 0.0 ? PhysicsStepSeconds : Steps.StepSeconds;
		const double Release = ReleaseSeconds ? ReleaseSeconds->GetFloat() : 0.0f;
		if (Release > 0.0)
		{
			/** Subtract a small number, so that a step of exactly 1/30 s and the nearest float to it give the same count. */
			Steps.Release = FMath::Max<uint64>(1, static_cast<uint64>(FMath::CeilToDouble(Release / Steps.StepSeconds - UE_DOUBLE_KINDA_SMALL_NUMBER)));
		}
		return Steps;
	}

	/** Redundant window size shared by C->S and S->C paths to prevent disagreement. */
	static int32 GetCadenceReplicationWindow()
	{
		/** Capped at the RPC batch limit: a larger window would make an honest client fail the server's RPC validation and be disconnected. */
		return FMath::Clamp(GCadenceInputReplicationWindow, 1, UE::Cadence::MaxInputEntriesPerRPC);
	}

	/** Maps local frame to server frame using the resolved tick offset; caller handles unresolved offset. */
	static uint64 CadenceToServerFrame(uint64 LocalFrame, int32 Offset)
	{
		return LocalFrame + static_cast<uint64>(static_cast<int64>(Offset));
	}
}

void UCadenceInputSubsystem::IngestReplicatedServerInput(APlayerController* PC, const UObject* Action, uint64 ServerFrame, const FCadenceNetInputEntry& NetEntry)
{
	/** Runtime-created UInputAction has no network identity; resolve it here. */
	const UInputAction* InputAction = Cast<UInputAction>(Action);
	UWorld* World = PC ? PC->GetWorld() : nullptr;
	if (InputAction == nullptr || World == nullptr)
	{
		return;
	}

	/** Ring keyed on PlayerId (the S->C wire identity), not PC, so both directions agree on the key. */
	const APlayerState* PS = PC->PlayerState;
	if (PS == nullptr)
	{
		return;
	}

	if (UCadenceInputSubsystem* Buffer = World->GetSubsystem<UCadenceInputSubsystem>())
	{
		Buffer->IngestServerEntry(PS->GetPlayerId(), ServerFrame, InputAction, MakeBufferEntry(NetEntry));
	}
}

bool UCadenceInputSubsystem::TakesOverAgeServerInput()
{
	return GCadenceInputApplyLateInput != 0;
}

bool UCadenceInputSubsystem::LogsInput()
{
	return GCadenceDebugLogInput != 0;
}

void UCadenceInputSubsystem::NoteOwnerStamp(FActionRing& Ring, uint64 ServerFrame, ETriggerEvent Events)
{
	if (Ring.NewestOwnerStamp == TNumericLimits<uint64>::Max() || ServerFrame > Ring.NewestOwnerStamp)
	{
		Ring.NewestOwnerStamp = ServerFrame;
		Ring.NewestOwnerEvents = Events;
	}
	else if (ServerFrame == Ring.NewestOwnerStamp)
	{
		Ring.NewestOwnerEvents |= Events;
	}
}

bool UCadenceInputSubsystem::IngestOverAgeServerInput(APlayerController* PC, const UObject* Action, uint64 ServerFrame, const FCadenceNetInputEntry& NetEntry)
{
	const UInputAction* InputAction = Cast<UInputAction>(Action);
	UWorld* World = PC ? PC->GetWorld() : nullptr;
	const APlayerState* PS = PC ? PC->PlayerState.Get() : nullptr;
	UCadenceInputSubsystem* Buffer = World ? World->GetSubsystem<UCadenceInputSubsystem>() : nullptr;
	if (GCadenceInputApplyLateInput == 0 || InputAction == nullptr || PS == nullptr || Buffer == nullptr)
	{
		return false;
	}
	FCadenceInputEntry Entry = MakeBufferEntry(NetEntry);
	if (UE::Cadence::IsAssignedPlayerId(PS->GetPlayerId()) && Buffer->ValidateServerInput(PS->GetPlayerId(), InputAction, ServerFrame, Entry))
	{
		Buffer->CarryOverAgeInput(PS->GetPlayerId(), ServerFrame, InputAction, Entry);
	}
	return true;
}

double UCadenceInputSubsystem::GetBooleanLevel(const FVector& Value)
{
	if (Value.IsNearlyZero())
	{
		return 0.0;
	}
	return (GCadenceInputBooleanThreeLevels == 0 || Value.X > 0.5) ? 1.0 : 0.5;
}

bool UCadenceInputSubsystem::SanitizeClientInput(const UInputAction& Action, FVector& InOutValue, uint8& InOutTriggerEventMask, float& InOutElapsedProcessedTime, float& InOutElapsedTriggeredTime)
{
	FVector Value = InOutValue;
	if (!FMath::IsFinite(Value.X) || !FMath::IsFinite(Value.Y) || !FMath::IsFinite(Value.Z)
		|| !FMath::IsFinite(InOutElapsedProcessedTime) || !FMath::IsFinite(InOutElapsedTriggeredTime))
	{
		return false;
	}

	if (InOutElapsedProcessedTime < 0.0f || InOutElapsedTriggeredTime < 0.0f)
	{
		return false;
	}

	/** Clamped, not dropped: the release of a hold past the bound carries the same elapsed time, and dropping it leaves the level latched. */
	const float MaxElapsedSeconds = GCadenceInputMaxElapsedSeconds;
	if (MaxElapsedSeconds > 0.0f)
	{
		InOutElapsedProcessedTime = FMath::Min(InOutElapsedProcessedTime, MaxElapsedSeconds);
	}

	/** Triggered time only accrues while processed time does. */
	InOutElapsedTriggeredTime = FMath::Min(InOutElapsedTriggeredTime, InOutElapsedProcessedTime);
	InOutTriggerEventMask &= static_cast<uint8>(AllTriggerEvents);

	/** The asset decides the type: a bool action takes one of its three levels, not an analog value, and an unknown type would reach GetMagnitude's checkf. */
	const EInputActionValueType ValueType = Action.ValueType;
	if (ValueType == EInputActionValueType::Boolean)
	{
		Value = FVector(GetBooleanLevel(Value), 0.0, 0.0);
	}
	else
	{
		/** An action named in cadence.Input.ActionMaxMagnitude takes its own bound; otherwise a cumulative action's value is a whole step's frames summed, so its bound is sized for a step, not a frame. */
		const double PerAction = ActionMaxMagnitude(&Action);
		const double MaxAxis = PerAction > 0.0 ? PerAction : (IsCumulativeAction(&Action)
			? GCadenceInputMaxCumulativeAxisMagnitude
			: GCadenceInputMaxAxisMagnitude);
		if (MaxAxis > 0.0)
		{
			Value = Value.BoundToCube(MaxAxis);
		}
		Value = FInputActionValue(ValueType, Value).Get<FVector>();
	}

	InOutValue = Value;
	return true;
}

bool UCadenceInputSubsystem::SanitizeReceivedInput(const UInputAction& Action, FCadenceNetInputEntry& InOutEntry)
{
	if (!SanitizeClientInput(Action, InOutEntry.Value, InOutEntry.TriggerEventMask, InOutEntry.ElapsedProcessedTime, InOutEntry.ElapsedTriggeredTime))
	{
		return false;
	}
	const EInputActionValueType ValueType = Action.ValueType;
	InOutEntry.ValueType = static_cast<uint8>(ValueType);

	/** Sub-step parts: a cumulative action's amounts bounded as a sum, a level action's changes each bounded as a value. */
	const int32 NumParts = FMath::Min(InOutEntry.SubStepPartFractions.Num(), InOutEntry.SubStepPartValues.Num());
	InOutEntry.SubStepPartFractions.SetNum(NumParts);
	InOutEntry.SubStepPartValues.SetNum(NumParts);
	if (NumParts > UE::Cadence::MaxSubStepPartsPerEntry)
	{
		InOutEntry.SubStepPartFractions.Reset();
		InOutEntry.SubStepPartValues.Reset();
	}
	const bool bCumulativeParts = IsCumulativeAction(&Action);
	const double PerAction = ActionMaxMagnitude(&Action);
	const double MaxLevel = PerAction > 0.0 ? PerAction : GCadenceInputMaxAxisMagnitude;
	FVector PartSum = FVector::ZeroVector;
	for (FVector& PartValue : InOutEntry.SubStepPartValues)
	{
		if (!FMath::IsFinite(PartValue.X) || !FMath::IsFinite(PartValue.Y) || !FMath::IsFinite(PartValue.Z))
		{
			return false;
		}
		PartValue = FInputActionValue(ValueType, PartValue).Get<FVector>();
		if (!bCumulativeParts && MaxLevel > 0.0)
		{
			PartValue = PartValue.BoundToCube(MaxLevel);
		}
		/** Magnitudes, so opposite-signed parts cannot cancel their way under the bound. */
		PartSum += PartValue.GetAbs();
	}
	const double MaxCumulative = PerAction > 0.0 ? PerAction : GCadenceInputMaxCumulativeAxisMagnitude;
	const double LargestSum = PartSum.GetAbsMax();
	if (bCumulativeParts && MaxCumulative > 0.0 && LargestSum > MaxCumulative)
	{
		for (FVector& PartValue : InOutEntry.SubStepPartValues)
		{
			PartValue *= MaxCumulative / LargestSum;
		}
	}
	return true;
}

bool UCadenceInputSubsystem::IsInputSourcePlayer(const APlayerState* PS)
{
	return PS != nullptr && !PS->IsABot() && UE::Cadence::IsAssignedPlayerId(PS->GetPlayerId());
}

void UCadenceInputSubsystem::IngestReplicatedInputHeartbeat(UWorld* World, int32 SourcePlayerId, uint64 NewestProcessedServerFrame, uint64 NewestAcceptedOwnerFrame)
{
	if (World == nullptr)
	{
		return;
	}

	if (UCadenceInputSubsystem* Buffer = World->GetSubsystem<UCadenceInputSubsystem>())
	{
		Buffer->OnClientReceivedHeartbeat(SourcePlayerId, NewestProcessedServerFrame, NewestAcceptedOwnerFrame);
	}
}

void UCadenceInputSubsystem::IngestReplicatedClientInput(UWorld* World, int32 SourcePlayerId, const UObject* Action, uint64 ServerFrame, const FCadenceNetInputEntry& NetEntry)
{
	const UInputAction* InputAction = Cast<UInputAction>(Action);
	if (World == nullptr || InputAction == nullptr)
	{
		return;
	}

	if (UCadenceInputSubsystem* Buffer = World->GetSubsystem<UCadenceInputSubsystem>())
	{
		Buffer->OnClientReceivedInput(SourcePlayerId, ServerFrame, InputAction, MakeBufferEntry(NetEntry));
	}
}

void UCadenceInputSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	LLM_SCOPE_BYTAG(Cadence_Input);
	Super::Initialize(Collection);

	UCadenceInputReplicationComponent::SetInputScheduler(GetWorld(), this);
	PostGarbageCollectHandle = FCoreUObjectDelegates::GetPostGarbageCollect().AddUObject(this, &UCadenceInputSubsystem::DropInputOfDeadActions);
}

void UCadenceInputSubsystem::PostInitialize()
{
	Super::PostInitialize();
	const UWorld* World = GetWorld();
	if (UCadenceSubsystem* Cadence = World ? World->GetSubsystem<UCadenceSubsystem>() : nullptr)
	{
		PerfCounters = &Cadence->GetPerfCountersMutable();
		CadenceSource = Cadence;
		RefreshCapacities(*Cadence);
		EngagementChangedHandle = Cadence->OnEngagementChanged().AddUObject(this, &UCadenceInputSubsystem::HandleEngagementChanged);
		HistoryBudgetChangedHandle = Cadence->OnHistoryBudgetChanged().AddUObject(this, &UCadenceInputSubsystem::HandleHistoryBudgetChanged);
	}
}

void UCadenceInputSubsystem::HandleEngagementChanged(bool bRunning)
{
	if (const UCadenceSubsystem* Cadence = bRunning ? CadenceSource.Get() : nullptr)
	{
		RefreshCapacities(*Cadence);
	}
	/** The next engagement counts its steps anew: nothing an owner's input is queued for, drained to or held at applies to it. */
	if (!bRunning)
	{
		RaiseAndResetOwnerSubStepState();
	}
}

void UCadenceInputSubsystem::ResetSubStepState()
{
	PendingSubStepInput.Reset();
	SubStepLevels.Reset();
	SubStepDrainedStep = INDEX_NONE;
	SubStepDrainedFraction = 0.0;
}

bool UCadenceInputSubsystem::IsOwnerRaised(const FSubStepLevelKey& Key) const
{
	const FOwnerRaiser* Owner = OwnerRaisers.Find(Key);
	return Owner != nullptr && Owner->Component.IsValid();
}

void UCadenceInputSubsystem::RaiseAndResetOwnerSubStepState()
{
	/** Taken out first: a raise can reach this subsystem again. The other clients were already sent these, so the server raises them too. */
	TArray<FPendingSubStepInput> Queued;
	for (TPair<FSubStepLevelKey, FSubStepLevel>& Pair : SubStepLevels)
	{
		if (Pair.Value.bFrameEndPending && IsOwnerRaised(Pair.Key))
		{
			Queued.Add(Pair.Value.FrameEnd);
		}
	}
	for (int32 Index = 0; Index < PendingSubStepInput.Num(); )
	{
		if (IsOwnerRaised(FSubStepLevelKey{ PendingSubStepInput[Index].SourcePlayerId, PendingSubStepInput[Index].Action.Get() }))
		{
			Queued.Add(PendingSubStepInput[Index]);
			PendingSubStepInput.RemoveAt(Index, EAllowShrinking::No);
		}
		else
		{
			++Index;
		}
	}
	for (auto It = SubStepLevels.CreateIterator(); It; ++It)
	{
		if (IsOwnerRaised(It.Key()))
		{
			It.RemoveCurrent();
		}
	}
	/** The component stays: a level the ring still holds forward is raised through it, as it was. */
	for (TPair<FSubStepLevelKey, FOwnerRaiser>& Pair : OwnerRaisers)
	{
		const TWeakObjectPtr<UCadenceInputReplicationComponent> Component = Pair.Value.Component;
		Pair.Value = FOwnerRaiser();
		Pair.Value.Component = Component;
	}
	SubStepDrainedStep = INDEX_NONE;
	SubStepDrainedFraction = 0.0;

	/** A world being torn down disengages too: nothing is raised into handlers of a world on its way out. */
	const UWorld* World = GetWorld();
	if (World == nullptr || World->bIsTearingDown)
	{
		return;
	}
	const bool bLog = GCadenceDebugLogServerInput != 0;
	for (FPendingSubStepInput& Part : Queued)
	{
		/** Through FireSubStepPart: a part whose component an earlier raise destroyed goes to the sinks, as a due part does. */
		Part.OwnerRaiseKind = ECadenceOwnerInputRaiseKind::Whole;
		FireSubStepPart(Part, bLog);
	}
}

void UCadenceInputSubsystem::HandleHistoryBudgetChanged()
{
	if (const UCadenceSubsystem* Cadence = CadenceSource.Get())
	{
		RefreshCapacities(*Cadence);
	}
}

void UCadenceInputSubsystem::DropInputOfDeadActions()
{
	for (TPair<int32, FSourceBuffer>& Source : SourceBuffers)
	{
		for (auto It = Source.Value.Actions.CreateIterator(); It; ++It)
		{
			if (It.Key().ResolveObjectPtr() == nullptr)
			{
				It.RemoveCurrent();
			}
		}
		for (auto It = Source.Value.WindowArrivalSlack.CreateIterator(); It; ++It)
		{
			if (It.Key().ResolveObjectPtr() == nullptr)
			{
				It.RemoveCurrent();
			}
		}
	}
	/** The records kept for a player's action go with it, or a player whose actions come and go would grow them for as long as it stays. */
	auto RemoveDead = [](auto& Map)
	{
		for (auto It = Map.CreateIterator(); It; ++It)
		{
			if (It.Key().Action.ResolveObjectPtr() == nullptr)
			{
				It.RemoveCurrent();
			}
		}
	};
	RemoveDead(SubStepLevels);
	RemoveDead(OwnerRaisers);
	RemoveDead(RemoteFrames);
	RemoveDead(LastForwardedSendIndex);
#if !UE_BUILD_SHIPPING
	RemoveDead(OwnerRaiseChecks);
#endif
}

void UCadenceInputSubsystem::RefreshCapacities(const UCadenceSubsystem& Cadence)
{
	const UE::Cadence::FCadenceHistoryBudget& Budget = Cadence.GetHistoryBudget();
	CachedLocalRingCapacity = Budget.FrameRecords;
	CachedRemoteRingCapacity = Budget.RemoteInputRecords;
	CachedMaxInputFrameLead = Budget.MaxInputFrameLead;
}

int32 UCadenceInputSubsystem::LocalRingCapacity() const
{
	return CachedLocalRingCapacity;
}

int32 UCadenceInputSubsystem::RemoteRingCapacity() const
{
	return CachedRemoteRingCapacity;
}

int64 UCadenceInputSubsystem::GetMaxInputFrameLead() const
{
	return CachedMaxInputFrameLead;
}

void UCadenceInputSubsystem::EnsureAppliedSlots(FActionRing& Ring) const
{
	const int32 Capacity = Ring.Slots.Num() > 0 ? Ring.Slots.Num() : RemoteRingCapacity();
	if (Ring.AppliedSlots.Num() != Capacity)
	{
		Ring.AppliedSlots.SetNum(Capacity);
	}
}

bool UCadenceInputSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	/** Gameplay worlds only; mirrors UCadenceSubsystem. */
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

void UCadenceInputSubsystem::Deinitialize()
{
	UCadenceInputReplicationComponent::SetInputScheduler(GetWorld(), nullptr);
	FCoreUObjectDelegates::GetPostGarbageCollect().Remove(PostGarbageCollectHandle);
	PostGarbageCollectHandle.Reset();
	if (UCadenceSubsystem* Cadence = CadenceSource.Get())
	{
		Cadence->OnEngagementChanged().Remove(EngagementChangedHandle);
		Cadence->OnHistoryBudgetChanged().Remove(HistoryBudgetChangedHandle);
	}
	EngagementChangedHandle.Reset();
	HistoryBudgetChangedHandle.Reset();
	PerfCounters = nullptr;
	CadenceSource.Reset();

	SourceBuffers.Reset();
	OwnerRaisers.Reset();
	RemoteFrames.Reset();
	LastForwardedSendIndex.Reset();
	ResetSubStepState();
	ApplyContexts.Reset();
	WireStamps.Reset();
	DispatchInstances.Reset();

	Super::Deinitialize();
}

void UCadenceInputSubsystem::GetMemoryFootprint(UE::Cadence::FCadenceMemoryFootprint& OutFootprint) const
{
	uint64 SlotBytes = 0;
	uint64 AppliedBytes = 0;
	uint64 PartBytes = 0;
	uint64 NumRings = 0;
	uint64 BufferBytes = SourceBuffers.GetAllocatedSize();
	auto PartsOf = [](const TArray<FFrameEntry>& Slots)
	{
		uint64 Bytes = 0;
		for (const FFrameEntry& Slot : Slots)
		{
			Bytes += Slot.Entry.SubStepParts.GetAllocatedSize();
		}
		return Bytes;
	};
	for (const TPair<int32, FSourceBuffer>& Source : SourceBuffers)
	{
		BufferBytes += Source.Value.Actions.GetAllocatedSize() + Source.Value.PendingAcceptForwards.GetAllocatedSize() + Source.Value.AcceptForwardedThrough.GetAllocatedSize();
		for (const TPair<TObjectKey<const UInputAction>, FActionRing>& Action : Source.Value.Actions)
		{
			++NumRings;
			SlotBytes += Action.Value.Slots.GetAllocatedSize();
			AppliedBytes += Action.Value.AppliedSlots.GetAllocatedSize();
			PartBytes += PartsOf(Action.Value.Slots) + PartsOf(Action.Value.AppliedSlots);
		}
	}
	OutFootprint.Add(TEXT("Input.Slots"), SlotBytes, NumRings);
	OutFootprint.Add(TEXT("Input.AppliedSlots"), AppliedBytes, NumRings);
	OutFootprint.Add(TEXT("Input.SubStepParts"), PartBytes);
	OutFootprint.Add(TEXT("Input.Buffers"), BufferBytes, SourceBuffers.Num());
	uint64 SubStepBytes = PendingSubStepInput.GetAllocatedSize() + SubStepLevels.GetAllocatedSize() + OwnerRaisers.GetAllocatedSize() + RemoteFrames.GetAllocatedSize() + LastForwardedSendIndex.GetAllocatedSize();
	for (const TPair<FSubStepLevelKey, FOwnerRaiser>& Raiser : OwnerRaisers)
	{
		SubStepBytes += Raiser.Value.PartsBeforeFrame.GetAllocatedSize();
	}
	for (const TPair<FSubStepLevelKey, FSubStepFrames>& Frames : RemoteFrames)
	{
		SubStepBytes += Frames.Value.PartsBeforeFrame.GetAllocatedSize();
	}
	OutFootprint.Add(TEXT("Input.SubStep"), SubStepBytes, OwnerRaisers.Num() + RemoteFrames.Num());
	OutFootprint.Add(TEXT("Input.WireStamps"), WireStamps.GetAllocatedSize(), WireStamps.Num());
	uint64 DispatchBytes = ApplyContexts.GetAllocatedSize() + DispatchInstances.GetAllocatedSize() + ServerInputSubscriptions.GetAllocatedSize() + LoggedUnsubscribedActions.GetAllocatedSize();
	/** The instances live outside the map, each with the arrays of the triggers and modifiers duplicated for it. */
	for (const TPair<TObjectKey<const UInputAction>, TUniquePtr<FCadenceInputActionInstance>>& Instance : DispatchInstances)
	{
		if (Instance.Value.IsValid())
		{
			DispatchBytes += sizeof(FCadenceInputActionInstance) + Instance.Value->GetTriggers().GetAllocatedSize() + Instance.Value->GetModifiers().GetAllocatedSize();
		}
	}
	OutFootprint.Add(TEXT("Input.Dispatch"), DispatchBytes, ApplyContexts.Num());
}

void UCadenceInputSubsystem::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	/** The dispatch instances own duplicated triggers and modifiers outside any UPROPERTY. */
	UCadenceInputSubsystem* This = CastChecked<UCadenceInputSubsystem>(InThis);
	for (TPair<TObjectKey<const UInputAction>, TUniquePtr<FCadenceInputActionInstance>>& Pair : This->DispatchInstances)
	{
		if (Pair.Value.IsValid())
		{
			Collector.AddPropertyReferences(StaticStruct<FCadenceInputActionInstance>(), Pair.Value.Get(), This);
		}
	}

	Super::AddReferencedObjects(InThis, Collector);
}

UCadenceInputSubsystem::FActionRing* UCadenceInputSubsystem::FindOrAddRing(int32 SourcePlayerId, const UInputAction* Action)
{
	LLM_SCOPE_BYTAG(Cadence_Input);
	FSourceBuffer& SourceBuffer = SourceBuffers.FindOrAdd(SourcePlayerId);

	/** Untrusted clients must not allocate unbounded per-source action rings; capped at MaxInputActionsPerSource. */
	if (SourceBuffer.IsRefusedByActionCap(Action))
	{
		/** Once per source: a hostile sender reaches this per entry, so an unthrottled warning would flood the log. */
		if (SourceBuffer.bLoggedActionCap)
		{
			return nullptr;
		}
		SourceBuffer.bLoggedActionCap = true;
		UE_CADENCE_LOG(Warning, "Input ring refused for '%ls': source pid=%d already holds %d distinct actions (cap %d).",
			*GetNameSafe(Action), SourcePlayerId, SourceBuffer.Actions.Num(), UE::Cadence::MaxInputActionsPerSource);
		return nullptr;
	}

	FActionRing& Ring = SourceBuffer.Actions.FindOrAdd(Action);
	/** A local player's ring is keyed by its frames and a remote player's by the server's steps, each the budget's depth in its own key; slots default to Frame==Max() to mark empty until written. */
	const int32 Capacity = IsLocalSourcePlayerId(SourcePlayerId) ? LocalRingCapacity() : RemoteRingCapacity();
	/** A ring sized under an earlier engage's budget starts over at the new size, since the slot a frame maps to moves with the capacity. */
	if (Ring.Slots.Num() != Capacity)
	{
		Ring = FActionRing();
		Ring.Slots.SetNum(Capacity);
	}
	return &Ring;
}

FCadenceInputArrivalSlack* UCadenceInputSubsystem::FSourceBuffer::FindOrAddWindowArrivalSlack(const UInputAction* Action)
{
	if (FCadenceInputArrivalSlack* Arrivals = FindWindowArrivalSlack(Action))
	{
		return Arrivals;
	}
	if (WindowArrivalSlack.Num() >= UE::Cadence::MaxInputActionsPerSource || IsRefusedByActionCap(Action))
	{
		return nullptr;
	}
	LLM_SCOPE_BYTAG(Cadence_Input);
	return &WindowArrivalSlack.Add(Action);
}

const UCadenceInputSubsystem::FActionRing* UCadenceInputSubsystem::FindRing(int32 SourcePlayerId, const UInputAction* Action) const
{
	if (const FSourceBuffer* SourceBuffer = SourceBuffers.Find(SourcePlayerId))
	{
		return SourceBuffer->Actions.Find(Action);
	}
	return nullptr;
}

void UCadenceInputSubsystem::IngestEntry(int32 SourcePlayerId, uint64 Frame, const UInputAction* Action, const FCadenceInputEntry& Entry)
{
	check(IsInGameThread());
	UE::Cadence::FCadencePerfScope IngestScope(PerfCounters, UE::Cadence::EPerfPhase::InputIngest);
	if (!UE::Cadence::IsAssignedPlayerId(SourcePlayerId) || Action == nullptr)
	{
		return;
	}

	/** Null if source hit its distinct-action cap and this is a new action; entry is dropped. */
	FActionRing* RingPtr = FindOrAddRing(SourcePlayerId, Action);
	if (RingPtr == nullptr)
	{
		return;
	}

	LLM_SCOPE_BYTAG(Cadence_Input);
	FActionRing& Ring = *RingPtr;
	FFrameEntry& Slot = Ring.Slots[Frame % Ring.Slots.Num()];
	/** Only the frame's first entry sets ArrivedAt, because a repeat or a later event of the frame is no newer news. Only the stale release on a client reads it. */
	if (Slot.Frame != Frame)
	{
		const UWorld* World = GetWorld();
		const bool bReadsArrivedAt = World && World->GetNetMode() == NM_Client && GCadenceInputSimProxyStaleRelease != 0;
		Slot.ArrivedAt = bReadsArrivedAt ? ToRingFrame(SourcePlayerId, UCadenceSubsystem::GetCadenceFrameNumber(World)) : TNumericLimits<uint64>::Max();
	}
	/** Read before the write: the newest frame before this one within a few frames (a forward can skip frames), while the ring still holds it, tells a level's start from its hold and a release from a gap. */
	const FCadenceInputEntry* Previous = nullptr;
	const int32 LookbackFrames = FMath::Min(4, Ring.Slots.Num() - 1);
	for (int32 Back = 1; Back <= LookbackFrames && Previous == nullptr && static_cast<uint64>(Back) <= Frame; ++Back)
	{
		const FFrameEntry& Candidate = Ring.Slots[(Frame - static_cast<uint64>(Back)) % Ring.Slots.Num()];
		Previous = (Candidate.Frame == Frame - static_cast<uint64>(Back)) ? &Candidate.Entry : nullptr;
	}
	Slot.Frame = Frame;
	Slot.Entry = Entry;
	NoteRemoteInputEdge(SourcePlayerId, Frame, Entry, Previous);

	/** Track highest frame for sim-proxy held-forward extrapolation. */
	if (Ring.NewestFrame == TNumericLimits<uint64>::Max() || Frame > Ring.NewestFrame)
	{
		Ring.NewestFrame = Frame;
	}
}

bool UCadenceInputSubsystem::IsLocalSourcePlayerId(int32 SourcePlayerId) const
{
	if (!UE::Cadence::IsAssignedPlayerId(SourcePlayerId) || GetWorld() == nullptr)
	{
		return true;
	}

	return FindLocalController(SourcePlayerId) != nullptr;
}

APlayerController* UCadenceInputSubsystem::FindLocalController(int32 SourcePlayerId) const
{
	const UWorld* World = GetWorld();
	if (World == nullptr || !UE::Cadence::IsAssignedPlayerId(SourcePlayerId))
	{
		return nullptr;
	}

	/** Iterate ALL local players, not just the first; split-screen player 2's ring must not be read through the remote (offset) branch. */
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		APlayerController* PC = It->Get();
		if (PC == nullptr || !PC->IsLocalController())
		{
			continue;
		}
		if (const APlayerState* PS = PC->PlayerState)
		{
			if (PS->GetPlayerId() == SourcePlayerId)
			{
				return PC;
			}
		}
	}

	return nullptr;
}

uint64 UCadenceInputSubsystem::ToRingFrame(int32 SourcePlayerId, uint64 LocalFrame) const
{
	/** Own ring is local-frame keyed; no conversion. */
	if (IsLocalSourcePlayerId(SourcePlayerId))
	{
		return LocalFrame;
	}

	/** Remote ring is server-frame keyed: the driver's mapping where it has one, else the tick offset, where unset falls back to identity (pre-handshake window), entries age out harmlessly. */
	uint64 Mapped = 0;
	if (MapLocalToServerFrameHook.IsBound() && MapLocalToServerFrameHook.Execute(LocalFrame, Mapped))
	{
		return Mapped;
	}
	const int32 Offset = UE::Cadence::GetTickOffset(GetWorld()).Get(0);
	const int64 RingFrame = static_cast<int64>(LocalFrame) + static_cast<int64>(Offset);
	return (RingFrame > 0) ? static_cast<uint64>(RingFrame) : 0;
}

bool UCadenceInputSubsystem::MapServerToLocalFrame(uint64 ServerFrame, uint64& OutLocalFrame) const
{
	if (MapServerToLocalFrameHook.IsBound() && MapServerToLocalFrameHook.Execute(ServerFrame, OutLocalFrame))
	{
		return OutLocalFrame > 0;
	}
	const TOptional<int32> TickOffset = UE::Cadence::GetTickOffset(GetWorld());
	if (!TickOffset.IsSet())
	{
		return false;
	}
	/** Computed as int64 with a negative guard: uint64 arithmetic underflows with a negative offset or early frames. */
	const int64 SignedLocalFrame = static_cast<int64>(ServerFrame) - static_cast<int64>(TickOffset.GetValue());
	if (SignedLocalFrame <= 0)
	{
		return false;
	}
	OutLocalFrame = static_cast<uint64>(SignedLocalFrame);
	return true;
}

const FCadenceInputEntry* UCadenceInputSubsystem::ReadNewestEntryAtOrBefore(int32 SourcePlayerId, uint64 Frame, const UInputAction* Action, uint64& OutFrame) const
{
	check(IsInGameThread());
	if (!UE::Cadence::IsAssignedPlayerId(SourcePlayerId) || Action == nullptr)
	{
		return nullptr;
	}

	const FActionRing* Ring = FindRing(SourcePlayerId, Action);
	if (Ring == nullptr || Ring->Slots.Num() == 0 || Ring->NewestFrame == TNumericLimits<uint64>::Max())
	{
		return nullptr;
	}

	/** Bound search to [min(Frame, NewestFrame), 0] to avoid replaying from a future frame and to start at a valid slot. */
	const int32 Capacity = Ring->Slots.Num();
	uint64 Search = FMath::Min(Frame, Ring->NewestFrame);

	/** Ring depth bounds the search; past that all entries are evicted. */
	for (int32 Steps = 0; Steps < Capacity; ++Steps)
	{
		const FFrameEntry& Slot = Ring->Slots[Search % Capacity];
		if (Slot.Frame == Search)
		{
			OutFrame = Search;
			return &Slot.Entry;
		}
		if (Search == 0)
		{
			break;
		}
		--Search;
	}
	return nullptr;
}

bool UCadenceInputSubsystem::ResolveInputForFrame(int32 SourcePlayerId, uint64 LocalFrame, const UInputAction* Action, ECadenceInputExtrapolation Extrapolation, FCadenceInputEntry& OutEntry, uint64& OutSourceFrame, bool bDecayHeld, float* OutDecayScale) const
{
	return ResolveInputForRingFrame(SourcePlayerId, ToRingFrame(SourcePlayerId, LocalFrame), Action, Extrapolation, OutEntry, OutSourceFrame, bDecayHeld, OutDecayScale);
}

bool UCadenceInputSubsystem::ResolveInputForRingFrame(int32 SourcePlayerId, uint64 RingFrame, const UInputAction* Action, ECadenceInputExtrapolation Extrapolation, FCadenceInputEntry& OutEntry, uint64& OutSourceFrame, bool bDecayHeld, float* OutDecayScale, bool bSkipDecay) const
{
	if (OutDecayScale != nullptr)
	{
		*OutDecayScale = 1.0f;
	}

	const bool bStaleRelease = Extrapolation == ECadenceInputExtrapolation::Unbounded && GCadenceInputSimProxyStaleRelease != 0;

	/** Authoritative: the real input for this frame always wins, edges included. */
	if (const FCadenceInputEntry* Exact = ReadEntry(SourcePlayerId, RingFrame, Action))
	{
		OutEntry = *Exact;
		OutSourceFrame = RingFrame;
		/** Drop the rest of a level that staleness already ended, its last level with its end, so that Verse sees one end and nothing more until a new Started. */
		if (bStaleRelease && IsSwallowedEnd(SourcePlayerId, RingFrame, OutEntry.TriggerEventMask, Action))
		{
			OutEntry.TriggerEventMask &= ~(EndEvents | LevelEvents);
			OutEntry.Value = FInputActionValue(OutEntry.Value.GetValueType(), FVector::ZeroVector);
		}
		return true;
	}

	if (!CadenceCanHoldInputForward(Extrapolation, IsCumulativeAction(Action)))
	{
		return false;
	}

	/** Hold forward the newest real (not synthesized) input at or before this frame. */
	uint64 HeldFrame = RingFrame;
	const FCadenceInputEntry* Held = ReadNewestEntryAtOrBefore(SourcePlayerId, RingFrame, Action, HeldFrame);
	if (Held == nullptr)
	{
		return false;
	}

	/** Bounded hold: drop (never decay) stale entries; staleness only means age in server-apply, not offset+latency in sim-proxy. */
	if (Extrapolation == ECadenceInputExtrapolation::Bounded)
	{
		const int32 MaxHeldForward = GCadenceInputMaxHeldForwardFrames;
		if (MaxHeldForward >= 0 && RingFrame > HeldFrame && (RingFrame - HeldFrame) > static_cast<uint64>(MaxHeldForward))
		{
			/** Count only dropped active entries; idle drops would spam counters every frame for inactive players. */
			if (IsEntryActive(*Held))
			{
				++DiagHeldForwardDropped;
			}
			return false;
		}
	}

	OutEntry = MakeHeldEntry(*Held);
	OutSourceFrame = HeldFrame;

	/** Stale release: a pure function of the ring, so that a resim fires what the forward pass fired from the same entries. */
	if (bStaleRelease && RingFrame > HeldFrame && EnumHasAnyFlags(OutEntry.TriggerEventMask, LevelEvents)
		&& GetHeldStaleFrames(SourcePlayerId, RingFrame, HeldFrame, Action) >= GetHeldLevelSteps(GetWorld()).Release)
	{
		/** The level ends once, on the first frame resolved past the limit, as the VerseInput proxy releases a stale input; a resim (bDecayHeld) steps every frame, the forward pass can skip frames, so it compares with the frame it ran last. */
		const FSourceBuffer* SourceBuffer = SourceBuffers.Find(SourcePlayerId);
		const uint64 LastForward = SourceBuffer ? SourceBuffer->LastForwardRingFrame : TNumericLimits<uint64>::Max();
		const uint64 Previous = !bDecayHeld && LastForward < RingFrame ? LastForward : RingFrame - 1;
		if (Previous > HeldFrame && IsStaleReleased(SourcePlayerId, Previous, Action))
		{
			return false;
		}
		OutEntry.Value = FInputActionValue(OutEntry.Value.GetValueType(), FVector::ZeroVector);
		OutEntry.TriggerEventMask = ETriggerEvent::Completed;
		return true;
	}

	/** A step past the instant the level is known held through ages it by the steps between; an axis fades with that age in a resim (Model 0) or in every step (Model 1), a button holds. */
	if (!bSkipDecay && RingFrame > HeldFrame && OutEntry.Value.GetValueType() != EInputActionValueType::Boolean)
	{
		const double AgeSteps = FMath::Max(static_cast<double>(RingFrame) - HeldKnownInstant(SourcePlayerId, static_cast<double>(HeldFrame)), 0.0);
		const float Scale = HeldDecayScale(AgeSteps, AgeSteps, Extrapolation, bDecayHeld);
		if (Scale != 1.0f)
		{
			OutEntry.Value = FInputActionValue(OutEntry.Value.GetValueType(), OutEntry.Value.Get<FVector>() * Scale);
		}
		if (OutDecayScale != nullptr)
		{
			*OutDecayScale = Scale;
		}
	}
	return true;
}

double UCadenceInputSubsystem::HeldKnownInstant(int32 SourcePlayerId, double EntryInstant) const
{
	const FSourceBuffer* SourceBuffer = SourceBuffers.Find(SourcePlayerId);
	double Reported = -1.0;
	if (SourceBuffer != nullptr && SourceBuffer->NewestProcessedServerFrame != TNumericLimits<uint64>::Max())
	{
		Reported = FMath::Max(Reported, static_cast<double>(SourceBuffer->NewestProcessedServerFrame));
	}
	/** A forwarded stream carries changes only: the owner's frames the server accepted without a change held the level. */
	if (SourceBuffer != nullptr && SourceBuffer->NewestAcceptedOwnerFrame != TNumericLimits<uint64>::Max())
	{
		Reported = FMath::Max(Reported, static_cast<double>(SourceBuffer->NewestAcceptedOwnerFrame));
	}
	/** Between arrivals the level stays known held: a change before the present less the transport would have arrived, so the instant moves with the head at its filtered offset, until a stalled stream's bound. */
	if (SourceBuffer != nullptr && SourceBuffer->KnownInstantHeadStamp >= 0.0 && PresentHeadInstant >= 0.0 && GCadenceInputSimProxyDecayKnownAdvance != 0)
	{
		const double Present = FMath::Min(PresentHeadInstant, SourceBuffer->KnownInstantHeadStamp + KnownAdvanceMaxSteps());
		Reported = FMath::Max(Reported, Present + SourceBuffer->KnownInstantOffset);
	}
	return FMath::Max(EntryInstant, Reported);
}

double UCadenceInputSubsystem::KnownAdvanceMaxSteps() const
{
	double StepSeconds = UCadenceSubsystem::GetPhysicsStepSeconds(GetWorld());
	if (StepSeconds <= 0.0)
	{
		StepSeconds = 1.0 / 30.0;
	}
	return FMath::Max(static_cast<double>(GCadenceInputSimProxyDecayKnownAdvanceMaxMs), 0.0) / 1000.0 / StepSeconds;
}

void UCadenceInputSubsystem::DateKnownInstant(FSourceBuffer& SourceBuffer, double ReportedInstant)
{
	if (PresentHeadInstant < 0.0)
	{
		return;
	}
	/** The nearest instant the arrivals vouch for, since a replay fades whatever lies past it; a leak of 2 percent of the elapsed steps lets one early arrival age out instead of holding the instant ahead for good. */
	constexpr double LeakPerStep = 0.02;
	const double Offset = ReportedInstant - PresentHeadInstant;
	if (SourceBuffer.KnownInstantHeadStamp < 0.0)
	{
		SourceBuffer.KnownInstantOffset = Offset;
	}
	else
	{
		const double Elapsed = FMath::Max(PresentHeadInstant - SourceBuffer.KnownInstantHeadStamp, 0.0);
		SourceBuffer.KnownInstantOffset = FMath::Max(SourceBuffer.KnownInstantOffset - LeakPerStep * Elapsed, Offset);
	}
	SourceBuffer.KnownInstantHeadStamp = PresentHeadInstant;
}

float UCadenceInputSubsystem::HeldDecayScale(double AgeFromSteps, double AgeToSteps, ECadenceInputExtrapolation Extrapolation, bool bDecayHeld) const
{
	/** Variable frame only: the fixed model keeps its replay a reproduction of the forward pass. */
	const int32 DecayModel = GCadenceInputSimProxyDecayModel;
	if (!(bDecayHeld || DecayModel == 1) || Extrapolation != ECadenceInputExtrapolation::Unbounded || !UCadenceSubsystem::IsVariableFrame(GetWorld())
		|| GCadenceInputSimProxyDecayEnable == 0)
	{
		return 1.0f;
	}
	double StepSeconds = UCadenceSubsystem::GetPhysicsStepSeconds(GetWorld());
	if (StepSeconds <= 0.0)
	{
		StepSeconds = 1.0 / 30.0;
	}
	const double Duration = FMath::Max(static_cast<double>(GCadenceInputSimProxyDecayDurationMs), 1.0) / 1000.0;
	const double Start = GCadenceInputSimProxyDecayStartScale;
	const double End = GCadenceInputSimProxyDecayEndScale;
	/** The ramp's integral from age 0: linear to Duration, flat after. */
	auto Integral = [Duration, Start, End](double Age) -> double
	{
		const double Clamped = FMath::Max(Age, 0.0);
		if (Clamped <= Duration)
		{
			return Start * Clamped + (End - Start) * Clamped * Clamped / (2.0 * Duration);
		}
		return Start * Duration + (End - Start) * Duration * 0.5 + End * (Clamped - Duration);
	};
	const double From = AgeFromSteps * StepSeconds;
	const double To = FMath::Max(AgeToSteps * StepSeconds, From);
	if (To - From <= UE_DOUBLE_SMALL_NUMBER)
	{
		return static_cast<float>(Start + (End - Start) * FMath::Clamp(From / Duration, 0.0, 1.0));
	}
	/** The part of the segment before the known instant is held at StartScale; the ramp runs from that instant, so the mean is over the whole segment. */
	const double HeldBefore = FMath::Max(FMath::Min(To, 0.0) - From, 0.0);
	return static_cast<float>((Start * HeldBefore + Integral(To) - Integral(From)) / (To - From));
}

bool UCadenceInputSubsystem::ResolveLevelBeforeStep(int32 SourcePlayerId, const UInputAction* Action, uint64 Step, bool bDecayHeld, FVector& OutLevel, double& OutInstant) const
{
	FCadenceInputEntry Previous;
	uint64 SourceFrame = 0;
	if (Step == 0 || !ResolveInputForRingFrame(SourcePlayerId, Step - 1, Action, ECadenceInputExtrapolation::Unbounded, Previous, SourceFrame, bDecayHeld, nullptr, /*bSkipDecay*/ true) || EntryEndsLevel(Previous))
	{
		return false;
	}
	OutLevel = Previous.Value.Get<FVector>();
	OutInstant = HeldKnownInstant(SourcePlayerId, static_cast<double>(SourceFrame) + static_cast<double>(Previous.SubStepFraction));
	return true;
}

bool UCadenceInputSubsystem::IsCumulativeInputAction(const UInputAction* Action)
{
	return IsCumulativeAction(Action);
}

void UCadenceInputSubsystem::NoteRemoteInputEdge(int32 SourcePlayerId, uint64 ServerFrame, const FCadenceInputEntry& Arrived, const FCadenceInputEntry* Previous)
{
	/** A local player's ring is local-frame keyed and its recorder dispatch marks its own edges. */
	if (GetWorld() == nullptr || GetWorld()->GetNetMode() != NM_Client || IsLocalSourcePlayerId(SourcePlayerId))
	{
		return;
	}
	/** A press or a release; a level after a frame without one (a binding on Triggered alone forwards no Started); a Triggered after a frame without one (a hold reaching its threshold); a level ending with nothing fired (a release the server made up). */
	const bool bPreviousHeld = Previous != nullptr && IsEntryActive(*Previous) && !EntryEndsLevel(*Previous);
	const bool bPreviousTriggered = bPreviousHeld && EnumHasAnyFlags(Previous->TriggerEventMask, ETriggerEvent::Triggered);
	const bool bEdge = EnumHasAnyFlags(Arrived.TriggerEventMask, EdgeEvents)
		|| (EnumHasAnyFlags(Arrived.TriggerEventMask, LevelEvents) && !bPreviousHeld)
		|| (EnumHasAnyFlags(Arrived.TriggerEventMask, ETriggerEvent::Triggered) && !bPreviousTriggered)
		|| (!IsEntryActive(Arrived) && bPreviousHeld);
	if (!bEdge)
	{
		return;
	}
	UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(GetWorld());
	if (StateCache == nullptr)
	{
		return;
	}
	/** The edge's instant with its sub-step fraction, mapped at or before: a slot's clock is where the frame before it ended, so the instant lies in that frame, the one a resim's step span fires the edge in and the one that starts a step. */
	uint64 LocalFrame = 0;
	const bool bMapped = StateCache->MapServerFrameToLocal(UCadenceSubsystem::EncodeStamp(static_cast<int64>(ServerFrame), static_cast<double>(FMath::Max(Arrived.SubStepFraction, 0.0f))), LocalFrame, /*bAtOrBefore*/ true);
	if (bMapped)
	{
		StateCache->MarkInputEdgeFrame(LocalFrame, SourcePlayerId);
	}
}

bool UCadenceInputSubsystem::ResolveInputOverSpan(int32 SourcePlayerId, const UInputAction* Action, const FCadenceStepSpan& Span, bool bDecayHeld, FCadenceInputEntry& OutEntry, float* OutDecayScale) const
{
	if (OutDecayScale != nullptr)
	{
		*OutDecayScale = 1.0f;
	}
	if (Action == nullptr || Span.Start < 0.0 || !(Span.End > Span.Start))
	{
		return false;
	}
	const bool bCumulative = IsCumulativeAction(Action);
	const bool bLevelAction = Action->ValueType != EInputActionValueType::Boolean && !bCumulative;
	const double EdgesFrom = Span.EdgesStart();
	const int64 FirstStep = FMath::FloorToInt64(EdgesFrom);
	const int64 LastStep = FMath::Max(FirstStep, FMath::CeilToInt64(Span.End) - 1);

	FVector Weighted = FVector::ZeroVector;
	ETriggerEvent Edges = ETriggerEvent::None;
	ETriggerEvent Held = ETriggerEvent::None;
	float LastScale = 1.0f;
	bool bAny = false;
	/** Whether any part of the span integrated a level other than zero: the level events ride on that, not on the mean, which opposing values can cancel. */
	bool bActiveIntegrated = false;
	/** A fresh press in the span fires whole, as the owner raised it and the server applies it. */
	TOptional<FVector> PressValue;
	/** A release staleness synthesized ends the level for the whole span: its frame raises the end alone, as the forward pass always has. */
	bool bSynthesizedEndInSpan = false;
	FCadenceInputEntry Newest = MakeIdleEntry(Action);
	for (int64 Step = FirstStep; Step <= LastStep; ++Step)
	{
		/** The level is weighed over the frame's own span; a step before it is scanned for its edges only. */
		const double From = FMath::Max(Span.Start, static_cast<double>(Step));
		const double To = FMath::Min(Span.End, static_cast<double>(Step + 1));
		const bool bWeighs = To > From;
		if (!bWeighs && static_cast<double>(Step + 1) <= EdgesFrom)
		{
			continue;
		}
		FCadenceInputEntry StepEntry;
		uint64 SourceFrame = static_cast<uint64>(Step);
		/** An idle step holds zero over its part of the span and fires nothing; a held level comes unscaled, its decay integrated over the span below. */
		if (!ResolveInputForRingFrame(SourcePlayerId, static_cast<uint64>(Step), Action, ECadenceInputExtrapolation::Unbounded, StepEntry, SourceFrame, bDecayHeld, nullptr, /*bSkipDecay*/ true))
		{
			continue;
		}
		/** The step's own entry takes effect at its fraction; a held level, or a release staleness synthesized, from the step's start. */
		const bool bOwnEntry = SourceFrame == static_cast<uint64>(Step);
		const bool bSynthesizedEnd = !bOwnEntry && EnumHasAnyFlags(StepEntry.TriggerEventMask, EndEvents);
		const double Instant = static_cast<double>(Step) + (bOwnEntry ? static_cast<double>(StepEntry.SubStepFraction) : 0.0);
		const double HeldInstant = HeldKnownInstant(SourcePlayerId, static_cast<double>(SourceFrame) + static_cast<double>(StepEntry.SubStepFraction));
		auto InstantInSpan = [EdgesFrom, &Span](double At) { return At >= EdgesFrom && At < Span.End; };
		auto PartInstant = [Step, &StepEntry](int32 Index) { return static_cast<double>(Step) + static_cast<double>(StepEntry.SubStepParts[Index].Fraction); };
		const bool bInstantInSpan = InstantInSpan(Instant);
		const bool bHasParts = bOwnEntry && !StepEntry.SubStepParts.IsEmpty();
		if (!bLevelAction)
		{
			/** A step's parts fire in the frames whose spans hold their instants, as the server fires each part: an amount summed, a button at its last part in the span; the start edge rides with the first part, the end edges with the last. */
			if (bHasParts)
			{
				FVector ValueInSpan = FVector::ZeroVector;
				bool bAnyPartInSpan = false;
				bool bFirstPartInSpan = false;
				bool bLastPartInSpan = false;
				const int32 NumParts = StepEntry.SubStepParts.Num();
				for (int32 Index = 0; Index < NumParts; ++Index)
				{
					if (InstantInSpan(PartInstant(Index)))
					{
						ValueInSpan = bCumulative ? ValueInSpan + StepEntry.SubStepParts[Index].Value : StepEntry.SubStepParts[Index].Value;
						bAnyPartInSpan = true;
						bFirstPartInSpan |= Index == 0;
						bLastPartInSpan |= Index == NumParts - 1;
					}
				}
				if (bAnyPartInSpan)
				{
					FCadenceInputEntry PartEntry = StepEntry;
					PartEntry.SubStepParts.Reset();
					PartEntry.Value = FInputActionValue(StepEntry.Value.GetValueType(), ValueInSpan);
					PartEntry.TriggerEventMask = (StepEntry.TriggerEventMask & LevelEvents) | (bCumulative ? ETriggerEvent::Triggered : ETriggerEvent::None)
						| (bFirstPartInSpan ? (StepEntry.TriggerEventMask & ETriggerEvent::Started) : ETriggerEvent::None)
						| (bLastPartInSpan ? (StepEntry.TriggerEventMask & EndEvents) : ETriggerEvent::None);
					if (bAny)
					{
						CadenceMergeInputEntry(OutEntry, PartEntry, bCumulative);
					}
					else
					{
						OutEntry = PartEntry;
					}
					bAny = true;
				}
				continue;
			}
			/** A step without parts fires whole in the frame whose span holds its instant: a held button once per step. */
			if (bInstantInSpan)
			{
				if (bAny)
				{
					CadenceMergeInputEntry(OutEntry, StepEntry, bCumulative);
				}
				else
				{
					OutEntry = StepEntry;
				}
				bAny = true;
			}
			continue;
		}
		/** Without parts an end edge leaves no level from the entry's instant on; with parts the last part is the level the step leaves, as the server weighs it: zero after a release, a level after a press that followed one. */
		const bool bEndsLevel = !bHasParts && EntryEndsLevel(StepEntry);
		const bool bEndsAfterLast = bHasParts ? (StepEntry.SubStepParts.Last().Value.IsNearlyZero() || !EnumHasAnyFlags(StepEntry.TriggerEventMask, LevelEvents)) : bEndsLevel;
		const FVector After = bEndsLevel ? FVector::ZeroVector : StepEntry.Value.Get<FVector>();
		if (bWeighs)
		{
			/** The step's changes in order: its client frames' parts, else its one change at its instant. */
			TArray<FCadenceInputLevelChange, TInlineAllocator<8>> Changes;
			if (bHasParts)
			{
				for (int32 Index = 0; Index < StepEntry.SubStepParts.Num(); ++Index)
				{
					Changes.Add({ PartInstant(Index), StepEntry.SubStepParts[Index].Value });
				}
				Changes.Sort([](const FCadenceInputLevelChange& A, const FCadenceInputLevelChange& B) { return A.Instant < B.Instant; });
			}
			else
			{
				Changes.Add({ Instant, After });
			}
			bool bIntegratedBeforeEnd = false;
			const double FirstChangeAt = FMath::Clamp(Changes[0].Instant, From, To);
			/** Each part of the span integrates its level scaled by the decay over the ages that part spans past the level's own instant. */
			if (FirstChangeAt > From)
			{
				FVector Before = Changes[0].Value;
				double BeforeInstant = HeldInstant;
				if (!bOwnEntry || ResolveLevelBeforeStep(SourcePlayerId, Action, static_cast<uint64>(Step), bDecayHeld, Before, BeforeInstant))
				{
					Weighted += Before * ((FirstChangeAt - From) * HeldDecayScale(From - BeforeInstant, FirstChangeAt - BeforeInstant, ECadenceInputExtrapolation::Unbounded, bDecayHeld));
					bIntegratedBeforeEnd |= bOwnEntry;
					bActiveIntegrated |= !Before.IsNearlyZero();
				}
			}
			for (int32 Index = 0; Index < Changes.Num(); ++Index)
			{
				const bool bLast = Index == Changes.Num() - 1;
				const double ChangeAt = FMath::Clamp(Changes[Index].Instant, From, To);
				const double Until = bLast ? To : FMath::Clamp(Changes[Index + 1].Instant, From, To);
				if (Until <= ChangeAt || (bLast && bEndsAfterLast))
				{
					continue;
				}
				const double KnownInstant = bLast ? HeldInstant : HeldKnownInstant(SourcePlayerId, Changes[Index].Instant);
				LastScale = HeldDecayScale(ChangeAt - KnownInstant, Until - KnownInstant, ECadenceInputExtrapolation::Unbounded, bDecayHeld);
				Weighted += Changes[Index].Value * ((Until - ChangeAt) * LastScale);
				bIntegratedBeforeEnd |= !bLast;
				bActiveIntegrated |= !Changes[Index].Value.IsNearlyZero();
			}
			/** The level's events ride with any part of it the span integrates: a held level, or what a release frame had left before its end. */
			if (!bEndsAfterLast || bIntegratedBeforeEnd)
			{
				Held |= StepEntry.TriggerEventMask & LevelEvents;
			}
		}
		/** The start edge rides with the first part and the end edges with the last, as the server fires them; without parts, every edge at the entry's instant. */
		const bool bStartsInSpan = bHasParts ? InstantInSpan(PartInstant(0)) : bInstantInSpan;
		const bool bEndsInSpan = bHasParts ? InstantInSpan(PartInstant(StepEntry.SubStepParts.Num() - 1)) : bInstantInSpan;
		Edges |= (bStartsInSpan ? (StepEntry.TriggerEventMask & ETriggerEvent::Started) : ETriggerEvent::None) | (bEndsInSpan ? (StepEntry.TriggerEventMask & EndEvents) : ETriggerEvent::None);
		if (bInstantInSpan)
		{
			bSynthesizedEndInSpan |= bSynthesizedEnd;
			/** A press standing alone in its step fires whole, as the server does for a lone fresh press; a step of several parts is weighed. */
			if (bOwnEntry && !bEndsAfterLast && StepEntry.SubStepParts.Num() <= 1 && EnumHasAnyFlags(StepEntry.TriggerEventMask, ETriggerEvent::Started))
			{
				PressValue = After;
				Held |= StepEntry.TriggerEventMask & LevelEvents;
				bActiveIntegrated = true;
			}
		}
		Newest = StepEntry;
		bAny = true;
	}
	if (!bAny)
	{
		return false;
	}
	if (bLevelAction)
	{
		if (bSynthesizedEndInSpan)
		{
			Weighted = FVector::ZeroVector;
			Held = ETriggerEvent::None;
			PressValue.Reset();
			bActiveIntegrated = false;
		}
		const FVector Mean = PressValue.IsSet() ? PressValue.GetValue() : Weighted / (Span.End - Span.Start);
		OutEntry = Newest;
		OutEntry.Value = FInputActionValue(Action->ValueType, Mean);
		/** The frame integrates the mean as its level, and raises the level events of any active level it integrated, as the server does; a release's frame still raises its end edge. */
		OutEntry.TriggerEventMask = Edges | (bActiveIntegrated ? Held : ETriggerEvent::None);
		if (OutDecayScale != nullptr)
		{
			*OutDecayScale = LastScale;
		}
	}
	OutEntry.SubStepFraction = 0.0f;
	OutEntry.SubStepParts.Reset();
	return OutEntry.TriggerEventMask != ETriggerEvent::None;
}

void UCadenceInputSubsystem::RecordAppliedPrediction(int32 SourcePlayerId, const UInputAction* Action, uint64 RingFrame, const FCadenceInputEntry& Entry)
{
	FActionRing* Ring = FindOrAddRing(SourcePlayerId, Action);
	if (Ring == nullptr)
	{
		return;
	}
	LLM_SCOPE_BYTAG(Cadence_Input);
	EnsureAppliedSlots(*Ring);
	FFrameEntry& Applied = Ring->AppliedSlots[RingFrame % Ring->AppliedSlots.Num()];
	Applied.Frame = RingFrame;
	Applied.Entry = Entry;
}

void UCadenceInputSubsystem::RecordAppliedOverSpan(int32 SourcePlayerId, const UInputAction* Action, const FCadenceStepSpan& Span)
{
	const int64 FirstStep = FMath::FloorToInt64(FMath::Max(Span.Start, 0.0));
	const int64 LastStep = FMath::Max(FirstStep, FMath::CeilToInt64(Span.End) - 1);
	for (int64 Step = FirstStep; Step <= LastStep; ++Step)
	{
		FCadenceInputEntry Entry;
		uint64 SourceFrame = static_cast<uint64>(Step);
		if (!ResolveInputForRingFrame(SourcePlayerId, static_cast<uint64>(Step), Action, ECadenceInputExtrapolation::Unbounded, Entry, SourceFrame, /*bDecayHeld*/ false))
		{
			Entry = MakeIdleEntry(Action);
		}
		RecordAppliedPrediction(SourcePlayerId, Action, static_cast<uint64>(Step), Entry);
	}
}

uint64 UCadenceInputSubsystem::GetHeldStaleFrames(int32 SourcePlayerId, uint64 RingFrame, uint64 HeldFrame, const UInputAction* Action) const
{
	/** The observer runs ahead of the server by its tick offset plus the latency, so an entry arrives some frames after its own. Those frames are not staleness. */
	uint64 Since = HeldFrame;
	const FActionRing* Ring = FindRing(SourcePlayerId, Action);
	if (Ring != nullptr && !Ring->Slots.IsEmpty())
	{
		const FFrameEntry& Slot = Ring->Slots[HeldFrame % Ring->Slots.Num()];
		if (Slot.Frame == HeldFrame && Slot.ArrivedAt != TNumericLimits<uint64>::Max())
		{
			Since = FMath::Max(Since, Slot.ArrivedAt);
		}
	}
	return RingFrame > Since ? RingFrame - Since : 0;
}

bool UCadenceInputSubsystem::IsStaleReleased(int32 SourcePlayerId, uint64 RingFrame, const UInputAction* Action) const
{
	if (GCadenceInputSimProxyStaleRelease == 0)
	{
		return false;
	}
	uint64 HeldFrame = RingFrame;
	const FCadenceInputEntry* Held = ReadNewestEntryAtOrBefore(SourcePlayerId, RingFrame, Action, HeldFrame);
	return Held != nullptr && HeldFrame < RingFrame && EnumHasAnyFlags(MakeHeldEntry(*Held).TriggerEventMask, LevelEvents)
		&& GetHeldStaleFrames(SourcePlayerId, RingFrame, HeldFrame, Action) >= GetHeldLevelSteps(GetWorld()).Release;
}

bool UCadenceInputSubsystem::IsSwallowedEnd(int32 SourcePlayerId, uint64 RingFrame, ETriggerEvent Mask, const UInputAction* Action) const
{
	/** A Started makes it a new activation, whose end is its own. */
	return EnumHasAnyFlags(Mask, EndEvents) && !EnumHasAnyFlags(Mask, ETriggerEvent::Started) && RingFrame > 0 && IsStaleReleased(SourcePlayerId, RingFrame - 1, Action);
}

const FCadenceInputEntry* UCadenceInputSubsystem::ReadEntry(int32 SourcePlayerId, uint64 Frame, const UInputAction* Action) const
{
	check(IsInGameThread());
	if (!UE::Cadence::IsAssignedPlayerId(SourcePlayerId) || Action == nullptr)
	{
		return nullptr;
	}

	/** Ring only allocated on first ingest; reads before first write or from pruned sources hit empty and divide by zero without this guard. */
	const FActionRing* Ring = FindRing(SourcePlayerId, Action);
	if (Ring != nullptr && !Ring->Slots.IsEmpty())
	{
		const FFrameEntry& Slot = Ring->Slots[Frame % Ring->Slots.Num()];
		if (Slot.Frame == Frame)
		{
			return &Slot.Entry;
		}
	}
	/** No entry means idle, warm-up, or evicted; caller treats as released/zero input. */
	return nullptr;
}

const FCadenceInputEntry* UCadenceInputSubsystem::ReadNewestEntry(int32 SourcePlayerId, const UInputAction* Action, uint64& OutFrame) const
{
	check(IsInGameThread());
	OutFrame = 0;
	if (!UE::Cadence::IsAssignedPlayerId(SourcePlayerId) || Action == nullptr)
	{
		return nullptr;
	}

	if (const FActionRing* Ring = FindRing(SourcePlayerId, Action))
	{
		/** Pruned sources keep map entries until sweep runs; check IsEmpty() despite NewestFrame being set. */
		if (Ring->NewestFrame != TNumericLimits<uint64>::Max() && !Ring->Slots.IsEmpty())
		{
			const FFrameEntry& Slot = Ring->Slots[Ring->NewestFrame % Ring->Slots.Num()];
			if (Slot.Frame == Ring->NewestFrame)
			{
				OutFrame = Ring->NewestFrame;
				return &Slot.Entry;
			}
		}
	}
	return nullptr;
}

void UCadenceInputSubsystem::PruneApplyContexts()
{
	/** Release contexts of destroyed pawns, and of pawns another player now owns (their key can never match again). */
	for (int32 Index = ApplyContexts.Num() - 1; Index >= 0; --Index)
	{
		FCadenceApplyContext& Context = ApplyContexts[Index];
		const APawn* Pawn = Context.BoundPawn.Get();
		const APlayerState* PawnPlayer = Pawn ? Pawn->GetPlayerState() : nullptr;
		if (Pawn == nullptr)
		{
			ApplyContexts.RemoveAtSwap(Index);
		}
		else if (PawnPlayer != nullptr && PawnPlayer->GetPlayerId() != Context.SourcePlayerId)
		{
			if (IsValid(Context.InputComponent))
			{
				Context.InputComponent->DestroyComponent();
			}
			ApplyContexts.RemoveAtSwap(Index);
		}
	}

	PruneDepartedSourceBuffers();
}

void UCadenceInputSubsystem::DumpAndResetDiagnosticCounters()
{
	UE_CADENCE_LOG(Display, "[cadence.Input] %ls heldForwardDropped=%d starvedServerFrames=%d reconcileOutOfWindow=%d prunedSources=%d",
		*CadenceWorldTag(GetWorld()), DiagHeldForwardDropped, DiagStarvedServerFrames, DiagReconcileOutOfWindow, DiagPrunedSources);
	UE_CADENCE_LOG(Display, "[cadence.Input.Net] %ls %ls", *CadenceWorldTag(GetWorld()), *NetStats.ToString());
	NetStats = FCadenceInputNetStats();

	/** Reset on read, making them per-test measurements, not session totals. */
	DiagHeldForwardDropped = 0;
	DiagStarvedServerFrames = 0;
	DiagReconcileOutOfWindow = 0;
	DiagPrunedSources = 0;
}

void UCadenceInputSubsystem::PruneDepartedSourceBuffers()
{
	/** Departed players must be pruned; PlayerIds never reuse and dead rings waste memory and CPU every sub-tick. */
	const UWorld* World = GetWorld();
	const AGameStateBase* GameState = World ? World->GetGameState() : nullptr;
	if (GameState == nullptr)
	{
		/** No authority on connected players; keep everything (safe) until GameState exists. */
		return;
	}

	/** Prune only on PRESENT-THEN-ABSENT: entries may arrive before PlayerState replicates, so "absent" alone deletes early input. */
	LivePlayerIdScratch.Reset();
	for (const APlayerState* PS : GameState->PlayerArray)
	{
		if (PS != nullptr)
		{
			LivePlayerIdScratch.Add(PS->GetPlayerId());
		}
	}

	for (TMap<int32, FSourceBuffer>::TIterator It = SourceBuffers.CreateIterator(); It; ++It)
	{
		const bool bLive = LivePlayerIdScratch.Contains(It.Key());
		if (bLive)
		{
			It.Value().bSeenConnected = true;
			continue;
		}

		if (It.Value().bSeenConnected)
		{
			++DiagPrunedSources;
			RemovePerActionState(It.Key());
			It.RemoveCurrent();
		}
	}
}

void UCadenceInputSubsystem::RemovePerActionState(int32 SourcePlayerId)
{
	auto RemoveFor = [SourcePlayerId](auto& Map)
	{
		for (auto It = Map.CreateIterator(); It; ++It)
		{
			if (It.Key().PlayerId == SourcePlayerId)
			{
				It.RemoveCurrent();
			}
		}
	};
	/** A queued part an owner's component was to raise has nothing left to raise it: dropped rather than left to fall to the sinks; every other part stays. */
	PendingSubStepInput.RemoveAll([this, SourcePlayerId](const FPendingSubStepInput& Queued) { return Queued.SourcePlayerId == SourcePlayerId && OwnerRaisers.Contains(FSubStepLevelKey{ SourcePlayerId, Queued.Action.Get() }); });
	RemoveFor(SubStepLevels);
	RemoveFor(OwnerRaisers);
	RemoveFor(RemoteFrames);
	RemoveFor(LastForwardedSendIndex);
#if !UE_BUILD_SHIPPING
	RemoveFor(OwnerRaiseChecks);
	for (auto It = WarnedOwnerRaiseMismatches.CreateIterator(); It; ++It)
	{
		if (It->Key.PlayerId == SourcePlayerId)
		{
			It.RemoveCurrent();
		}
	}
#endif
}

void UCadenceInputSubsystem::AddServerInputSubscription(const UInputAction* Action, ETriggerEvent TriggerEventMask)
{
	if (Action == nullptr || TriggerEventMask == ETriggerEvent::None)
	{
		return;
	}
	ETriggerEvent* Subscribed = ServerInputSubscriptions.Find(Action);
	if (Subscribed == nullptr)
	{
		LLM_SCOPE_BYTAG(Cadence_Input);
		Subscribed = &ServerInputSubscriptions.Add(Action, ETriggerEvent::None);
	}
	if ((*Subscribed & TriggerEventMask) != TriggerEventMask)
	{
		*Subscribed |= TriggerEventMask;
		bServerInputSubscriptionsDirty = true;
	}
}

void UCadenceInputSubsystem::SyncServerInputSubscriptions()
{
	UCadenceSubsystem* Cadence = GetWorld() ? GetWorld()->GetSubsystem<UCadenceSubsystem>() : nullptr;
	if (Cadence == nullptr || !bServerInputSubscriptionsDirty)
	{
		return;
	}
	bServerInputSubscriptionsDirty = false;
	for (const TPair<TObjectKey<const UInputAction>, ETriggerEvent>& Pair : ServerInputSubscriptions)
	{
		if (const UInputAction* Action = Pair.Key.ResolveObjectPtr())
		{
			Cadence->ServerAddInputSubscription(Action, Pair.Value);
		}
	}
}

void UCadenceInputSubsystem::RecordFanOutSent(const FCadenceNetInputBatch& Batch)
{
	++NetStats.FanOutBatchesSent;
	NetStats.FanOutEntriesSent += Batch.NumEntries();
}

void UCadenceInputSubsystem::FireServerInputForFrame(uint64 CadenceFrame)
{
	check(IsInGameThread());
	UE::Cadence::FCadencePerfScope ApplyScope(PerfCounters, UE::Cadence::EPerfPhase::InputApply);

	/** Main gate shared with client capture/replication; RunFixedTicks restricts to server authority. */
	if (GCadenceInputEnable == 0)
	{
		return;
	}

	UWorld* World = GetWorld();
	if (World == nullptr)
	{
		return;
	}

	PruneApplyContexts();

	/** The newest frame the server applied input for, which late input is measured against. */
	LastServerAppliedFrame = CadenceFrame;

	/** CadenceFrame is solver-frame basis; client stamped each entry at its target server frame. */
	const bool bLog = GCadenceDebugLogServerInput != 0;

	TArray<TWeakObjectPtr<APlayerState>> SourceStates;
	SnapshotPlayerStates(SourceStates);

	TArray<const UInputAction*> BoundActions;
	FCadenceInputSinks Sinks;
	for (const TWeakObjectPtr<APlayerState>& PSWeak : SourceStates)
	{
		const APlayerState* PS = PSWeak.Get();
		if (!IsInputSourcePlayer(PS))
		{
			continue;
		}

		/** A local controller's input is processed by its own input stack. */
		const APlayerController* SourcePC = PS->GetPlayerController();
		if (SourcePC == nullptr || SourcePC->IsLocalController())
		{
			continue;
		}
		const int32 SourcePlayerId = PS->GetPlayerId();

#if !UE_BUILD_SHIPPING
		if (GCadenceDebugCheckOwnerRaises != 0)
		{
			CheckOwnerRaises(SourcePlayerId, CadenceFrame);
		}
		else if (!OwnerRaiseChecks.IsEmpty())
		{
			OwnerRaiseChecks.Reset();
		}
#endif

		/** Decided once per action before any dispatch, so every component and the fan-out see the same applied input. */
		LandLateOwnerInput(SourcePlayerId, CadenceFrame);
		ResolveServerAppliedInput(SourcePlayerId, CadenceFrame);

		/** Sub-step input, variable frame only: the step's input fires in parts at their instants (FireDueSubStepInput), which only the variable frame drains. */
		if (CadenceIsSubStepInputEnabled() && UCadenceSubsystem::IsVariableFrame(GetWorld()))
		{
			QueueSubStepInput(*PS, SourcePlayerId, CadenceFrame);
			continue;
		}

		/** Gathered before any dispatch: a fired handler can destroy the controller or change components. */
		Sinks.Reset();
		GatherInputSinks(*PS, ECadenceInputPass::Server, /*bIncludePawn*/ true, Sinks);
		for (const TWeakObjectPtr<UEnhancedInputComponent>& Sink : Sinks)
		{
			ApplyServerInputToComponent(SourcePlayerId, CadenceFrame, Sink, BoundActions, bLog);
		}

		/** A handler may have destroyed the controller. */
		if (APlayerController* LivePC = PS->GetPlayerController(); LivePC != nullptr && OnServerInputApplied.IsBound())
		{
			BroadcastServerAppliedInput(*LivePC, SourcePlayerId, CadenceFrame);
		}
	}

	SyncServerInputSubscriptions();
	FanOutServerInput(CadenceFrame);
}

void UCadenceInputSubsystem::QueueSubStepInput(const APlayerState& PS, int32 SourcePlayerId, uint64 Frame)
{
	LLM_SCOPE_BYTAG(Cadence_Input);
	/** What a sink binds is what the server applies and what clients must send, as ApplyServerInputToComponent registers; before the buffer check, since a filtering client sends nothing until it is subscribed. */
	FCadenceInputSinks Sinks;
	GatherInputSinks(PS, ECadenceInputPass::Server, /*bIncludePawn*/ true, Sinks);
	TArray<const UInputAction*> BoundActions;
	for (const TWeakObjectPtr<UEnhancedInputComponent>& Sink : Sinks)
	{
		if (Sink.IsValid())
		{
			GatherBoundActions(Sink.Get(), BoundActions);
			for (const UInputAction* Bound : BoundActions)
			{
				AddServerInputSubscription(Bound, AllTriggerEvents);
			}
		}
	}

	const FSourceBuffer* SourceBuffer = SourceBuffers.Find(SourcePlayerId);
	if (SourceBuffer == nullptr)
	{
		return;
	}

	for (const TPair<TObjectKey<const UInputAction>, FActionRing>& ActionPair : SourceBuffer->Actions)
	{
		const UInputAction* Action = ActionPair.Key.ResolveObjectPtr();
		const FCadenceInputEntry* Applied = Action ? FindAppliedEntry(SourcePlayerId, Frame, Action) : nullptr;
		if (Applied == nullptr)
		{
			continue;
		}

		FPendingSubStepInput Part;
		Part.Player = &PS;
		Part.SourcePlayerId = SourcePlayerId;
		Part.Frame = Frame;
		Part.Action = Action;

		/** A step with parts fires per part: each with the events of the client frame that made it, and an edge no part carries by position, the start edge on the first and the end edge on the last. */
		if (!Applied->SubStepParts.IsEmpty())
		{
			ETriggerEvent CarriedEdges = ETriggerEvent::None;
			for (const FCadenceInputEntry::FSubStepPart& StepPart : Applied->SubStepParts)
			{
				CarriedEdges |= StepPart.Events & EdgeEvents;
			}
			const ETriggerEvent PositionalEdges = Applied->TriggerEventMask & EdgeEvents & ~CarriedEdges;
			/** A cumulative part is an amount of its own and fires Triggered even where the frame's mask had none. */
			const ETriggerEvent PartAmountEvents = IsCumulativeAction(Action) ? ETriggerEvent::Triggered : ETriggerEvent::None;
			/** A part with no events at the instant of one with events is the window's copy of the same client frame: the one with events stands for it. */
			TArray<FCadenceInputEntry::FSubStepPart, TInlineAllocator<UE::Cadence::MaxSubStepPartsPerEntry>> FiredParts;
			for (const FCadenceInputEntry::FSubStepPart& StepPart : Applied->SubStepParts)
			{
				const bool bCopyOfEventPart = StepPart.Events == ETriggerEvent::None
					&& Applied->SubStepParts.ContainsByPredicate([&StepPart](const FCadenceInputEntry::FSubStepPart& Other) { return Other.Events != ETriggerEvent::None && Other.Fraction == StepPart.Fraction; });
				if (!bCopyOfEventPart)
				{
					FiredParts.Add(StepPart);
				}
			}
			for (int32 Index = 0; Index < FiredParts.Num(); ++Index)
			{
				const FCadenceInputEntry::FSubStepPart& StepPart = FiredParts[Index];
				Part.Fraction = StepPart.Fraction;
				Part.Entry = *Applied;
				Part.Entry.SubStepParts.Reset();
				Part.Entry.Value = FInputActionValue(Applied->Value.GetValueType(), StepPart.Value);
				/** A part that came over the wire has no events of its own and keeps the step's held events. */
				const bool bOwnEvents = StepPart.Events != ETriggerEvent::None;
				if (bOwnEvents)
				{
					Part.Entry.ElapsedProcessedTime = StepPart.ElapsedProcessedTime;
					Part.Entry.ElapsedTriggeredTime = StepPart.ElapsedTriggeredTime;
				}
				ETriggerEvent Events = (bOwnEvents ? StepPart.Events : (Applied->TriggerEventMask & LevelEvents)) | PartAmountEvents;
				if (Index == 0)
				{
					Events |= PositionalEdges & ETriggerEvent::Started;
				}
				if (Index == FiredParts.Num() - 1)
				{
					Events |= PositionalEdges & EndEvents;
				}
				Part.Entry.TriggerEventMask = Events;
				PendingSubStepInput.Add(Part);
			}
			continue;
		}

		/** An idle step fires nothing; a level fires once, where the step's value took effect. */
		if (Applied->TriggerEventMask == ETriggerEvent::None)
		{
			continue;
		}
		Part.Fraction = Applied->SubStepFraction;
		Part.Entry = *Applied;
		Part.Entry.SubStepParts.Reset();
		PendingSubStepInput.Add(Part);
	}
}

void UCadenceInputSubsystem::FireDueSubStepInput(double FrameStartInstant, int64 EndStep, double EndFraction)
{
	check(IsInGameThread());
	UE::Cadence::FCadencePerfScope ApplyScope(PerfCounters, UE::Cadence::EPerfPhase::InputApply);
	SubStepDrainedStep = EndStep;
	SubStepDrainedFraction = EndFraction;
	if (PendingSubStepInput.IsEmpty())
	{
		return;
	}
	const bool bLog = GCadenceDebugLogServerInput != 0;

	/** Taken out first: a fired handler can queue more or reach this subsystem again. */
	TArray<FPendingSubStepInput> Due;
	for (int32 Index = 0; Index < PendingSubStepInput.Num(); )
	{
		const FPendingSubStepInput& Part = PendingSubStepInput[Index];
		if (CadenceSubStepIsDue(static_cast<int64>(Part.Frame), Part.Fraction, EndStep, EndFraction))
		{
			Due.Add(Part);
			PendingSubStepInput.RemoveAt(Index, EAllowShrinking::No);
		}
		else
		{
			++Index;
		}
	}
	/** Stable: the parts of one player at one instant keep the order they were queued in, which is each action's own. */
	Due.StableSort([](const FPendingSubStepInput& A, const FPendingSubStepInput& B)
	{
		return (A.Frame != B.Frame) ? (A.Frame < B.Frame) : ((A.Fraction != B.Fraction) ? (A.Fraction < B.Fraction) : (A.SourcePlayerId < B.SourcePlayerId));
	});
	if (bLog && !Due.IsEmpty())
	{
		UE_CADENCE_LOG(Log, "[server] sub-step frame ending at %lld+%.3f fires %d part(s), %d still queued", EndStep, EndFraction, Due.Num(), PendingSubStepInput.Num());
	}
	if (CadenceIsSubStepWeightLevelsEnabled())
	{
		FireWeightedSubStepInput(Due, FrameStartInstant, static_cast<double>(EndStep) + EndFraction, bLog);
		return;
	}
	for (const FPendingSubStepInput& Part : Due)
	{
		FireSubStepPart(Part, bLog);
	}
}

void UCadenceInputSubsystem::FireWeightedSubStepInput(TConstArrayView<FPendingSubStepInput> Due, double FrameStartInstant, double FrameEndInstant, bool bLog)
{
	TMap<FSubStepLevelKey, TArray<FCadenceInputLevelChange, TInlineAllocator<8>>> Changes;
	TMap<FSubStepLevelKey, int32> LastIndex;
	TMap<FSubStepLevelKey, ETriggerEvent> Masks;
	/** The actions whose due parts end an activation and go on past it: one mean and one mask cannot hold both sides of the end. */
	TSet<FSubStepLevelKey> EndsAndGoesOn;
	for (int32 Index = 0; Index < Due.Num(); ++Index)
	{
		const FPendingSubStepInput& Part = Due[Index];
		const UInputAction* Action = Part.Action.Get();
		/** Bools keep their edges, cumulative actions their amounts and position actions (cadence.Input.PerPartActions) the values the owner raised: per part. */
		if (Action == nullptr || Action->ValueType == EInputActionValueType::Boolean || IsCumulativeAction(Action) || CadenceIsPerPartAction(Action))
		{
			/** A level this action left while it was weighted is not the level before its next weighted frame. */
			if (CadenceIsPerPartAction(Action))
			{
				SubStepLevels.Remove(FSubStepLevelKey{ Part.SourcePlayerId, Action });
			}
			FireSubStepPart(Part, bLog);
			continue;
		}
		const FSubStepLevelKey Key{ Part.SourcePlayerId, Action };
		Changes.FindOrAdd(Key).Add({ static_cast<double>(Part.Frame) + static_cast<double>(Part.Fraction), Part.Entry.Value.Get<FVector>() });
		LastIndex.FindOrAdd(Key) = Index;
		ETriggerEvent& Mask = Masks.FindOrAdd(Key, ETriggerEvent::None);
		/** Only input an owner's component raises is held, so only it has parts on both sides of an end to tell apart; the Cadence Input flow is weighed as it was. */
		if (EnumHasAnyFlags(Mask, EndEvents) && IsOwnerRaised(Key))
		{
			EndsAndGoesOn.Add(Key);
		}
		Mask |= Part.Entry.TriggerEventMask;
	}

	for (TPair<FSubStepLevelKey, TArray<FCadenceInputLevelChange, TInlineAllocator<8>>>& Pair : Changes)
	{
		/** Fired part by part, as the owner raised them: the end comes before what follows it, and the level left is the last part's. */
		if (EndsAndGoesOn.Contains(Pair.Key))
		{
			FSubStepLevel& Ended = SubStepLevels.FindOrAdd(Pair.Key);
			Ended.Last = Due[LastIndex.FindChecked(Pair.Key)];
			Ended.bHasLast = true;
			Ended.bFrameEndPending = false;
			for (const FPendingSubStepInput& Part : Due)
			{
				if (FSubStepLevelKey{ Part.SourcePlayerId, Part.Action.Get() } == Pair.Key)
				{
					FireSubStepPart(Part, bLog);
				}
			}
			continue;
		}
		TArray<FCadenceInputLevelChange, TInlineAllocator<8>>& Timeline = Pair.Value;
		Timeline.Sort([](const FCadenceInputLevelChange& A, const FCadenceInputLevelChange& B) { return A.Instant < B.Instant; });
		FSubStepLevel& State = SubStepLevels.FindOrAdd(Pair.Key);
		/** An ended activation leaves no level: a release's value is zero and a tap's part has both edges; a new press given its step's end edge still holds. */
		const bool bLastEnded = EnumHasAnyFlags(State.Last.Entry.TriggerEventMask, EndEvents) && State.Last.bEndedLast.Get(State.Last.Entry.Value.Get<FVector>().IsNearlyZero() || EnumHasAnyFlags(State.Last.Entry.TriggerEventMask, ETriggerEvent::Started));
		const bool bOwnerRaised = IsOwnerRaised(Pair.Key);
		const bool bLevelHeld = State.bHasLast && !(bOwnerRaised && bLastEnded);
		const FVector HeldBefore = bLevelHeld ? State.Last.Entry.Value.Get<FVector>() : FVector::ZeroVector;
		const FVector Weighted = CadenceWeighInputOverSpan(HeldBefore, Timeline, FrameStartInstant, FrameEndInstant, /*bCumulative*/ false);

		/** The step integrates the frame's mean; the end edges wait for the frame-end part. */
		const FPendingSubStepInput& LastPart = Due[LastIndex.FindChecked(Pair.Key)];
		const ETriggerEvent Mask = Masks.FindChecked(Pair.Key);

		/** Fired whole, as the owner raised it: a one-frame tap ending the activation the last part began, and a fresh press. */
		const FVector LastValue = LastPart.Entry.Value.Get<FVector>();
		const bool bTap = bLevelHeld && EnumHasAnyFlags(State.Last.Entry.TriggerEventMask, ETriggerEvent::Started) && EnumHasAnyFlags(Mask, ETriggerEvent::Completed | ETriggerEvent::Canceled) && LastValue.IsNearlyZero();
		const bool bFreshPress = HeldBefore.IsNearlyZero() && Timeline.Num() == 1 && EnumHasAnyFlags(Mask, ETriggerEvent::Started);
		/** One part with both edges is a client frame's tap: it has no level to weigh. */
		const bool bOnePartTap = bOwnerRaised && Timeline.Num() == 1 && EnumHasAnyFlags(Mask, ETriggerEvent::Started) && EnumHasAnyFlags(Mask, EndEvents);
		if (bTap || bOnePartTap || bFreshPress)
		{
			FireSubStepPart(LastPart, bLog);
			/** A handler of that raise can have removed the entry (a disengage) or moved it (an owner's input raised whole): found again by its key, and left alone when it is gone. */
			if (FSubStepLevel* Fired = SubStepLevels.Find(Pair.Key))
			{
				Fired->Last = LastPart;
				Fired->bHasLast = true;
				Fired->bFrameEndPending = false;
			}
			continue;
		}
		FPendingSubStepInput Fired = LastPart;
		Fired.Entry.Value = FInputActionValue(LastPart.Entry.Value.GetValueType(), Weighted);
		Fired.Entry.TriggerEventMask = (Mask & ~(ETriggerEvent::Completed | ETriggerEvent::Canceled)) | ETriggerEvent::Triggered;
		Fired.OwnerRaiseKind = ECadenceOwnerInputRaiseKind::WeightedMean;
		FireSubStepPart(Fired, bLog);

		/** Found again after the raise, as above: an entry a handler removed takes no level from this frame. */
		FSubStepLevel* After = SubStepLevels.Find(Pair.Key);
		if (After == nullptr)
		{
			continue;
		}
		/** After the step the sinks hold what the frame ended on, so no captured state carries the mean. */
		After->Last = LastPart;
		After->bHasLast = true;
		/** The frame-end level carries Triggered only while it is a level; a release is its end edge alone. */
		const ETriggerEvent EndEdges = Mask & (ETriggerEvent::Completed | ETriggerEvent::Canceled);
		After->FrameEnd = LastPart;
		After->FrameEnd.OwnerRaiseKind = ECadenceOwnerInputRaiseKind::FrameEndLevel;
		After->FrameEnd.Entry.TriggerEventMask = EndEdges | ((LastValue.IsNearlyZero() && EndEdges != ETriggerEvent::None) ? ETriggerEvent::None : ETriggerEvent::Triggered);
		After->bFrameEndPending = !Weighted.Equals(LastValue) || EndEdges != ETriggerEvent::None;
	}
}

void UCadenceInputSubsystem::FireSubStepFrameEndLevels()
{
	check(IsInGameThread());
	UE::Cadence::FCadencePerfScope ApplyScope(PerfCounters, UE::Cadence::EPerfPhase::InputApply);
	const bool bLog = GCadenceDebugLogServerInput != 0;
	/** Taken out first: a handler of one raise can remove or move the entries the others are in. */
	TArray<FPendingSubStepInput, TInlineAllocator<8>> FrameEnds;
	for (TPair<FSubStepLevelKey, FSubStepLevel>& Pair : SubStepLevels)
	{
		if (Pair.Value.bFrameEndPending)
		{
			Pair.Value.bFrameEndPending = false;
			FrameEnds.Add(Pair.Value.FrameEnd);
		}
	}
	for (const FPendingSubStepInput& FrameEnd : FrameEnds)
	{
		FireSubStepPart(FrameEnd, bLog);
	}
}

void UCadenceInputSubsystem::FireSubStepPart(const FPendingSubStepInput& Part, bool bLog)
{
	const APlayerState* PS = Part.Player.Get();
	const UInputAction* Action = Part.Action.Get();
	if (PS == nullptr || Action == nullptr)
	{
		return;
	}

	/** A Verse action the owner's component raises: the component forwards and fans it out itself. */
	if (FireOwnerRaiser(Part, bLog))
	{
		return;
	}

	if (bLog)
	{
		UE_CADENCE_LOG(Log, "[server] sub-step part %ls pid=%d trigger=%ls value=%ls sf=%llu+%.3f",
			*GetNameSafe(Action), Part.SourcePlayerId, *UE::Input::LexToString(Part.Entry.TriggerEventMask),
			*Part.Entry.Value.Get<FVector>().ToString(), (unsigned long long)Part.Frame, Part.Fraction);
	}

	FCadenceInputSinks Sinks;
	GatherInputSinks(*PS, ECadenceInputPass::Server, /*bIncludePawn*/ true, Sinks);
	TArray<const UInputAction*> BoundActions;
	for (const TWeakObjectPtr<UEnhancedInputComponent>& Sink : Sinks)
	{
		if (!Sink.IsValid())
		{
			continue;
		}
		GatherBoundActions(Sink.Get(), BoundActions);
		if (!BoundActions.Contains(Action))
		{
			continue;
		}
		const int32 NumFired = FireBuffered(Sink.Get(), Action, Part.Entry);
		if (bLog && NumFired > 0)
		{
			UE_CADENCE_LOG(Log, "[server] sub-step fire %ls on %ls pid=%d trigger=%ls value=%ls sf=%llu+%.3f",
				*GetNameSafe(Action), *GetNameSafe(Sink.Get()), Part.SourcePlayerId, *UE::Input::LexToString(Part.Entry.TriggerEventMask),
				*Part.Entry.Value.Get<FVector>().ToString(), (unsigned long long)Part.Frame, Part.Fraction);
		}
	}

	/** As BroadcastServerAppliedInput, for this part only; a handler above may have destroyed the controller. */
	APlayerController* PC = PS->GetPlayerController();
	if (PC == nullptr || !OnServerInputApplied.IsBound() || Part.Entry.TriggerEventMask == ETriggerEvent::None)
	{
		return;
	}
	TWeakObjectPtr<APlayerController> WeakPC(PC);
	for (const ETriggerEvent Event : FiringOrder)
	{
		APlayerController* LivePC = WeakPC.Get();
		if (LivePC == nullptr || !Part.Action.IsValid())
		{
			return;
		}
		if (EnumHasAnyFlags(Part.Entry.TriggerEventMask, Event))
		{
			OnServerInputApplied.Broadcast(*LivePC, Action, Event, Part.Entry, Part.Frame);
		}
	}
}

void UCadenceInputSubsystem::BroadcastServerAppliedInput(APlayerController& SourcePC, int32 SourcePlayerId, uint64 ServerFrame)
{
	const FSourceBuffer* SourceBuffer = SourceBuffers.Find(SourcePlayerId);
	if (SourceBuffer == nullptr)
	{
		return;
	}

	/** Copied before any broadcast: a listener runs gameplay code that can add sources and reallocate the buffers. */
	TArray<TPair<TWeakObjectPtr<const UInputAction>, FCadenceInputEntry>, TInlineAllocator<8>> Applied;
	for (const TPair<TObjectKey<const UInputAction>, FActionRing>& ActionPair : SourceBuffer->Actions)
	{
		const UInputAction* Action = ActionPair.Key.ResolveObjectPtr();
		const FCadenceInputEntry* Entry = Action ? FindAppliedEntry(SourcePlayerId, ServerFrame, Action) : nullptr;
		if (Entry != nullptr && Entry->TriggerEventMask != ETriggerEvent::None)
		{
			Applied.Emplace(Action, *Entry);
		}
	}

	TWeakObjectPtr<APlayerController> WeakPC(&SourcePC);
	for (const TPair<TWeakObjectPtr<const UInputAction>, FCadenceInputEntry>& Pair : Applied)
	{
		for (const ETriggerEvent Event : FiringOrder)
		{
			APlayerController* PC = WeakPC.Get();
			if (PC == nullptr)
			{
				return;
			}
			const UInputAction* Action = Pair.Key.Get();
			if (Action == nullptr)
			{
				break;
			}
			if (EnumHasAnyFlags(Pair.Value.TriggerEventMask, Event))
			{
				OnServerInputApplied.Broadcast(*PC, Action, Event, Pair.Value, ServerFrame);
			}
		}
	}
}

bool UCadenceInputSubsystem::HasLocalRecorder(const APlayerController* PC)
{
	return PC != nullptr && Cast<UCadencePlayerInput>(PC->PlayerInput) != nullptr;
}

void UCadenceInputSubsystem::ResolveServerAppliedInput(int32 SourcePlayerId, uint64 ServerFrame)
{
	FSourceBuffer* SourceBuffer = SourceBuffers.Find(SourcePlayerId);
	if (SourceBuffer == nullptr)
	{
		return;
	}

	LLM_SCOPE_BYTAG(Cadence_Input);
	for (TPair<TObjectKey<const UInputAction>, FActionRing>& ActionPair : SourceBuffer->Actions)
	{
		const UInputAction* Action = ActionPair.Key.ResolveObjectPtr();
		if (Action == nullptr)
		{
			continue;
		}
		FActionRing& Ring = ActionPair.Value;

		EnsureAppliedSlots(Ring);

		FCadenceInputEntry Applied;
		uint64 SourceFrame = ServerFrame;
		if (!ResolveInputForFrame(SourcePlayerId, ServerFrame, Action, ECadenceInputExtrapolation::Bounded, Applied, SourceFrame))
		{
			/** Count only starvation (was active, now missing), not idle. */
			uint64 NewestFrame = 0;
			const FCadenceInputEntry* Newest = ReadNewestEntry(SourcePlayerId, Action, NewestFrame);
			if (Newest != nullptr && IsEntryActive(*Newest))
			{
				++DiagStarvedServerFrames;
			}
			Applied = MakeIdleEntry(Action);
		}

		/** Sub-step input: a level held forward from an earlier step holds from this step's start. */
		if (SourceFrame != ServerFrame)
		{
			Applied.SubStepFraction = 0.0f;
			Applied.SubStepParts.Reset();
		}

		/** A late edge fires once, with the first frame applied after it arrived. */
		Applied.TriggerEventMask |= Ring.PendingLateEdges;
		Ring.PendingLateEdges = ETriggerEvent::None;

		FFrameEntry& Slot = Ring.AppliedSlots[ServerFrame % Ring.AppliedSlots.Num()];
		Slot.Frame = ServerFrame;
		Slot.Entry = Applied;
		Slot.CarriedLateEdges = ETriggerEvent::None;
	}

	SourceBuffer->LastAppliedFrame = ServerFrame;
}

void UCadenceInputSubsystem::NoteServerInputWindowHead(int32 SourcePlayerId, const UInputAction* Action, uint64 ServerFrame)
{
	check(IsInGameThread());
	FSourceBuffer* SourceBuffer = SourceBuffers.Find(SourcePlayerId);
	if (SourceBuffer == nullptr)
	{
		return;
	}
	if (FCadenceInputArrivalSlack* Arrivals = SourceBuffer->FindWindowArrivalSlack(Action))
	{
		Arrivals->NoteWindowHead(ServerFrame, SourceBuffer->LastAppliedFrame);
	}
}

bool UCadenceInputSubsystem::ConsumeServerInputSlack(int32 SourcePlayerId, int32& OutSlackSteps)
{
	check(IsInGameThread());
	FSourceBuffer* SourceBuffer = SourceBuffers.Find(SourcePlayerId);
	if (SourceBuffer == nullptr)
	{
		return false;
	}
	bool bSampled = SourceBuffer->EventArrivalSlack.Consume(OutSlackSteps);
	for (TPair<TObjectKey<const UInputAction>, FCadenceInputArrivalSlack>& Window : SourceBuffer->WindowArrivalSlack)
	{
		int32 WindowSlack = 0;
		if (Window.Value.Consume(WindowSlack))
		{
			OutSlackSteps = bSampled ? FMath::Min(OutSlackSteps, WindowSlack) : WindowSlack;
			bSampled = true;
		}
	}
	return bSampled;
}

const FCadenceInputEntry* UCadenceInputSubsystem::FindAppliedEntry(int32 SourcePlayerId, uint64 ServerFrame, const UInputAction* Action) const
{
	const FActionRing* Ring = FindRing(SourcePlayerId, Action);
	if (Ring == nullptr || Ring->AppliedSlots.IsEmpty())
	{
		return nullptr;
	}

	const FFrameEntry& Slot = Ring->AppliedSlots[ServerFrame % Ring->AppliedSlots.Num()];
	return (Slot.Frame == ServerFrame) ? &Slot.Entry : nullptr;
}

void UCadenceInputSubsystem::FanOutServerInput(uint64 ServerFrame)
{
	UE::Cadence::FCadencePerfScope FanOutScope(PerfCounters, UE::Cadence::EPerfPhase::InputFanOut);
	UWorld* World = GetWorld();
	UCadenceSubsystem* Cadence = World ? World->GetSubsystem<UCadenceSubsystem>() : nullptr;
	if (Cadence == nullptr || GCadenceInputReplicateToSimProxies == 0)
	{
		return;
	}

	const int32 ReplWindow = GetCadenceReplicationWindow();
	const uint64 Oldest = (ServerFrame >= (static_cast<uint64>(ReplWindow) - 1)) ? (ServerFrame - (static_cast<uint64>(ReplWindow) - 1)) : 0;

	TArray<FCadenceInputHeartbeat> Heartbeats;
	FCadenceNetInputBatch Batch;
	for (const TPair<int32, FSourceBuffer>& SourcePair : SourceBuffers)
	{
		const int32 SourcePlayerId = SourcePair.Key;
		if (!UE::Cadence::IsAssignedPlayerId(SourcePlayerId))
		{
			continue;
		}

		/** A listen-server host's own input is authoritative as captured: its ring is what was applied, captured up to the previous frame (capture runs after this). */
		const bool bLocalSource = IsLocalSourcePlayerId(SourcePlayerId);

		/** A listen host's own ring is keyed by its frames, which the variable frame does not map one to one onto steps. */
		if (bLocalSource && UCadenceSubsystem::IsVariableFrame(GetWorld()))
		{
			continue;
		}
		const uint64 NewestProcessed = bLocalSource
			? ((ServerFrame > 0) ? ServerFrame - 1 : TNumericLimits<uint64>::Max())
			: SourcePair.Value.LastAppliedFrame;
		if (NewestProcessed == TNumericLimits<uint64>::Max())
		{
			continue;
		}

		Batch.Windows.Reset();
		/** Forward on accept carried what the owner sent; what the server ran instead (a held level, an idle gap, a late edge carried forward) has to reach the proxies through this window. */
		bool bAppliedDiffers = false;
		/** Whether the heartbeat has news of the source a client reads: the server accepted a frame of its owner's for a step inside the window read below or ahead of it, or one of its actions held a level or raised an event in that window. */
		const uint64 NewestAccepted = SourcePair.Value.NewestAcceptedOwnerFrame;
		bool bSourceActive = NewestAccepted != TNumericLimits<uint64>::Max() && NewestAccepted >= Oldest;
		for (const TPair<TObjectKey<const UInputAction>, FActionRing>& ActionPair : SourcePair.Value.Actions)
		{
			const UInputAction* Action = ActionPair.Key.ResolveObjectPtr();
			/** The path that accepted an entry forwards it: the component for an action it raises, which the owner has no Cadence record of to echo against; this fan-out otherwise. */
			if (Action == nullptr)
			{
				continue;
			}
			if (OwnerRaisers.Contains(FSubStepLevelKey{ SourcePlayerId, Action }))
			{
				for (uint64 Frame = Oldest; Frame <= ServerFrame && !bSourceActive; ++Frame)
				{
					const FCadenceInputEntry* Entry = bLocalSource ? ReadEntry(SourcePlayerId, Frame, Action) : FindAppliedEntry(SourcePlayerId, Frame, Action);
					bSourceActive = Entry != nullptr && IsEntryActive(*Entry);
				}
				continue;
			}

			/** Redundant window self-heals dropped packets; windows with activity carry the explicit idle frames after it. */
			FCadenceNetInputActionWindow& Window = Batch.Windows.AddDefaulted_GetRef();
			Window.Action = Action;
			bool bAnyActive = false;
			for (uint64 Frame = Oldest; Frame <= ServerFrame; ++Frame)
			{
				const FCadenceInputEntry* Entry = bLocalSource ? ReadEntry(SourcePlayerId, Frame, Action) : FindAppliedEntry(SourcePlayerId, Frame, Action);
				if (Entry != nullptr)
				{
					bAnyActive |= IsEntryActive(*Entry);
					Window.Entries.Add(MakeNetEntry(Frame, *Entry, *Action));
					if (ForwardsOnAccept() && !bLocalSource && !bAppliedDiffers)
					{
						const FCadenceInputEntry* Sent = ReadEntry(SourcePlayerId, Frame, Action);
						bAppliedDiffers = Sent == nullptr || !IsSameInputLevel(*Sent, *Entry) || Sent->TriggerEventMask != Entry->TriggerEventMask;
					}
				}
			}
			bSourceActive |= bAnyActive;
			if (Window.Entries.IsEmpty() || !bAnyActive)
			{
				Batch.Windows.Pop(EAllowShrinking::No);
			}
		}
		/** Forward on accept: the frame just applied completes any step the accept forward still held back for a newer stamp that never came. */
		if (ForwardsOnAccept() && !bLocalSource)
		{
			FlushAcceptForwards(SourcePlayerId, Cadence->FindManagerForPlayer(SourcePlayerId), ServerFrame);
		}
		Batch.TrimToWireLimits();
		if (!Batch.Windows.IsEmpty() && ensure(Batch.IsWithinWireLimits()))
		{
			/** Forward on accept: the other clients got this source's entries as they were accepted, so a window that ran them as sent is the owner's echo alone; a listen host's own input has no accept path and fans out as before. */
			if (ForwardsOnAccept() && !bLocalSource && !bAppliedDiffers)
			{
				Cadence->ServerSendOwnerInputEcho(SourcePlayerId, Batch);
			}
			else
			{
				Cadence->ServerFanOutProxyInput(SourcePlayerId, Batch);
			}
		}

		/** A client reads the heartbeat only to date a level it holds for this player: one who held nothing in the window needs none. */
		if (!bSourceActive)
		{
			continue;
		}
		++NumHeartbeatEntriesSent;
		FCadenceInputHeartbeat& Heartbeat = Heartbeats.AddDefaulted_GetRef();
		Heartbeat.SourcePlayerId = SourcePlayerId;
		Heartbeat.ServerFrame = static_cast<uint32>(NewestProcessed);
		Heartbeat.AcceptedFrame = (SourcePair.Value.NewestAcceptedOwnerFrame != TNumericLimits<uint64>::Max()) ? static_cast<uint32>(SourcePair.Value.NewestAcceptedOwnerFrame) : 0;
	}

	/** After the windows, so a client that gets both in one packet lands the entries before the heartbeat that dates them. */
	if (!Heartbeats.IsEmpty())
	{
		Cadence->ServerFanOutInputHeartbeat(Heartbeats);
	}
}

void UCadenceInputSubsystem::IngestServerEntry(int32 SourcePlayerId, uint64 ServerFrame, const UInputAction* Action, FCadenceInputEntry Entry)
{
	check(IsInGameThread());
	if (!UE::Cadence::IsAssignedPlayerId(SourcePlayerId) || Action == nullptr)
	{
		return;
	}

	if (!ValidateServerInput(SourcePlayerId, Action, ServerFrame, Entry))
	{
		return;
	}

	FSourceBuffer* SourceBuffer = SourceBuffers.Find(SourcePlayerId);
	if (FCadenceInputArrivalSlack* Arrivals = SourceBuffer ? SourceBuffer->FindOrAddWindowArrivalSlack(Action) : nullptr)
	{
		Arrivals->NoteWindowEntry(ServerFrame, IsEntryActive(Entry), SourceBuffer->LastAppliedFrame);
	}

	/** A frame already applied cannot change: storing it would make the fan-out report input the server never ran. */
	if (SourceBuffer != nullptr && SourceBuffer->LastAppliedFrame != TNumericLimits<uint64>::Max() && ServerFrame <= SourceBuffer->LastAppliedFrame)
	{
		/** An action a component raises (Verse input) has its late input raised by that path when it arrives: an edge of it carried from here as well is raised a second time, with no hold time. */
		const bool bRaisedByItsOwnPath = GCadenceInputApplyLateInput != 0 && IsOwnerRaised(FSubStepLevelKey{ SourcePlayerId, Action });
		if (bRaisedByItsOwnPath)
		{
			/** The stamp counts as seen all the same: its re-send must not look like new input once the component is gone. */
			if (FActionRing* RaisedRing = SourceBuffer->Actions.Find(Action))
			{
				NoteOwnerStamp(*RaisedRing, ServerFrame, Entry.TriggerEventMask);
			}
		}
		else if (!CarryLateInput(SourcePlayerId, ServerFrame, SourceBuffer->LastAppliedFrame, Action, Entry))
		{
			CarryLateEdges(SourcePlayerId, ServerFrame, SourceBuffer->LastAppliedFrame, Action, Entry);
		}
		return;
	}
	/** A player's first entry has no applied frame of its own to be late against: stored at a frame the server already ran, the frames after it hold its level but none fires its edges. */
	const bool bSourceNeverApplied = SourceBuffer == nullptr || SourceBuffer->LastAppliedFrame == TNumericLimits<uint64>::Max();
	if (GCadenceInputApplyLateInput != 0 && bSourceNeverApplied && LastServerAppliedFrame != TNumericLimits<uint64>::Max() && ServerFrame <= LastServerAppliedFrame)
	{
		if (CarryLateInput(SourcePlayerId, ServerFrame, LastServerAppliedFrame, Action, Entry))
		{
			return;
		}
		/** Inside the bound it is stored at its stamp as before, for the frames after it to hold; its edges are carried, unless a component raises the action and with it its late input. */
		if (!IsOwnerRaised(FSubStepLevelKey{ SourcePlayerId, Action }))
		{
			CarryLateEdges(SourcePlayerId, ServerFrame, LastServerAppliedFrame, Action, Entry);
		}
	}

	/** The wire carries no part events: where the component already gave the step a client frame's part, with the value the bounds and the validation left it, that part stands for the one the wire brings, each stored part for one arrived part. */
	if (const FCadenceInputEntry* Stored = ReadEntry(SourcePlayerId, ServerFrame, Action))
	{
		TBitArray<> GivenParts(false, Stored->SubStepParts.Num());
		for (FCadenceInputEntry::FSubStepPart& ArrivedPart : Entry.SubStepParts)
		{
			for (int32 StoredIndex = 0; StoredIndex < Stored->SubStepParts.Num(); ++StoredIndex)
			{
				const FCadenceInputEntry::FSubStepPart& StoredPart = Stored->SubStepParts[StoredIndex];
				if (!GivenParts[StoredIndex] && StoredPart.Events != ETriggerEvent::None && StoredPart.Fraction == ArrivedPart.Fraction)
				{
					GivenParts[StoredIndex] = true;
					ArrivedPart = StoredPart;
					break;
				}
			}
		}
		/** A cumulative action's parts are bounded as the step's sum, and a stored part was bounded against other parts than the ones arriving with it now. */
		if (IsCumulativeAction(Action) && GivenParts.Contains(true))
		{
			const double CumulativeBound = CumulativeStepBound(Action);
			FVector Used = FVector::ZeroVector;
			for (FCadenceInputEntry::FSubStepPart& ArrivedPart : Entry.SubStepParts)
			{
				ArrivedPart.Value = TakeCumulativeBudget(Used, ArrivedPart.Value, CumulativeBound);
			}
		}
	}

	/** Forward on accept: a frame the ring did not hold at this level and events is news for the other clients; the redundant re-send of a frame is not. */
	if (ForwardsOnAccept())
	{
		const FCadenceInputEntry* Existing = ReadEntry(SourcePlayerId, ServerFrame, Action);
		FSourceBuffer& Accepting = SourceBuffers.FindOrAdd(SourcePlayerId);
		if (Existing == nullptr || !IsSameInputLevel(*Existing, Entry) || Existing->TriggerEventMask != Entry.TriggerEventMask || Existing->SubStepParts.Num() != Entry.SubStepParts.Num())
		{
			Accepting.PendingAcceptForwards.Add(Action);
		}
		/** The owner's stream is seen through this frame; the heartbeat tells the other clients, whose proxies hold the forwarded level as known through it rather than fading it past the processed frame. */
		Accepting.NewestAcceptedOwnerFrame = (Accepting.NewestAcceptedOwnerFrame == TNumericLimits<uint64>::Max()) ? ServerFrame : FMath::Max(Accepting.NewestAcceptedOwnerFrame, ServerFrame);
	}
	IngestEntry(SourcePlayerId, ServerFrame, Action, Entry);
	/** The ring the ingest just wrote, looked up without the cap and capacity checks of FindOrAddRing: this runs for every entry in time. */
	FSourceBuffer* Ingested = (GCadenceInputApplyLateInput != 0) ? SourceBuffers.Find(SourcePlayerId) : nullptr;
	if (FActionRing* Ring = Ingested ? Ingested->Actions.Find(Action) : nullptr)
	{
		NoteOwnerStamp(*Ring, ServerFrame, Entry.TriggerEventMask);
		/** The owner's input is in time again: a late entry after this one is judged by the hold-forward bound afresh. */
		Ring->bLateInputIsNewest = false;
	}
}

bool UCadenceInputSubsystem::CarryLateInput(int32 SourcePlayerId, uint64 ServerFrame, uint64 LastAppliedFrame, const UInputAction* Action, const FCadenceInputEntry& Entry)
{
	/** An action a component raises for this player (Verse input) has its late input raised by that path on arrival: applied here too it would fire twice. */
	if (GCadenceInputApplyLateInput == 0 || IsCumulativeAction(Action) || IsOwnerRaised(FSubStepLevelKey{ SourcePlayerId, Action }))
	{
		return false;
	}
	/** A stamp older than the applied records reach would share its record with a recent frame: the receive bound keeps such a stamp out, and this holds without it. */
	const uint64 LateDepth = static_cast<uint64>(FMath::Max<int64>(1, static_cast<int64>(RemoteRingCapacity()) - GetMaxInputFrameLead()));
	if (LastAppliedFrame >= ServerFrame + LateDepth)
	{
		return false;
	}
	FSourceBuffer* SourceBuffer = SourceBuffers.Find(SourcePlayerId);
	FActionRing* Ring = SourceBuffer != nullptr ? SourceBuffer->Actions.Find(Action) : nullptr;

	/** An older stamp than the newest that arrived is not the owner's last word: its level is superseded, and its edges go on through CarryLateEdges. */
	const uint64 NewestOwnerStamp = Ring != nullptr ? Ring->NewestOwnerStamp : TNumericLimits<uint64>::Max();
	const bool bFirstArrival = NewestOwnerStamp == TNumericLimits<uint64>::Max() || ServerFrame > NewestOwnerStamp;
	if (!bFirstArrival && ServerFrame != NewestOwnerStamp)
	{
		return false;
	}
	if (Ring != nullptr)
	{
		NoteOwnerStamp(*Ring, ServerFrame, Entry.TriggerEventMask);
	}

	/** Inside the hold-forward bound the held level stands in for the entry and CarryLateEdges brings its edges, as it always did; past it nothing of the entry would reach the game, and once a late entry was taken the newer late ones are too, until the owner's input is in time again. */
	const int32 MaxHeldForward = GCadenceInputMaxHeldForwardFrames;
	const bool bPastBound = MaxHeldForward >= 0 && LastAppliedFrame >= ServerFrame && (LastAppliedFrame - ServerFrame) > static_cast<uint64>(MaxHeldForward);
	const bool bFollowsLateInput = Ring != nullptr && (Ring->bLateInputIsNewest || Ring->LateOwnerInput.IsSet());
	if (!bPastBound && !bFollowsLateInput)
	{
		return false;
	}

	/** Only an entry the server takes gets a ring: one left to CarryLateEdges must not use up a place under the action cap. */
	Ring = FindOrAddRing(SourcePlayerId, Action);
	if (Ring == nullptr)
	{
		return false;
	}
	NoteOwnerStamp(*Ring, ServerFrame, Entry.TriggerEventMask);

	/** The record CarryLateEdges keeps per late frame, so that either path fires an edge of the frame once however often it is re-sent. */
	EnsureAppliedSlots(*Ring);
	FFrameEntry& Slot = Ring->AppliedSlots[ServerFrame % Ring->AppliedSlots.Num()];
	if (Slot.Frame != ServerFrame)
	{
		Slot.Frame = ServerFrame;
		Slot.Entry = MakeIdleEntry(Action);
		Slot.CarriedLateEdges = ETriggerEvent::None;
	}
	const ETriggerEvent NewEdges = Entry.TriggerEventMask & EdgeEvents & ~(Slot.Entry.TriggerEventMask | Slot.CarriedLateEdges);
	Slot.CarriedLateEdges |= NewEdges;

	/** No news without a new edge: a re-send of the stamp, or a level the server already ran at that frame, as its held level guessed it or as the owner sends back what the server's echo corrected its record to. */
	if (NewEdges == ETriggerEvent::None && (!bFirstArrival || IsSameInputLevel(Slot.Entry, Entry)))
	{
		return true;
	}

	/** The level events of a stamp are taken once too, with its applied frame or with a late entry: a re-send that adds an edge brings that edge alone, or a handler bound to the level fires twice for one frame of input. */
	const ETriggerEvent AppliedLevelEvents = bFirstArrival ? ETriggerEvent::None : (Slot.Entry.TriggerEventMask & ~EdgeEvents);
	const ETriggerEvent NewLevelEvents = Entry.TriggerEventMask & ~EdgeEvents & ~(Slot.CarriedLateEdges | AppliedLevelEvents);
	Slot.CarriedLateEdges |= NewLevelEvents;
	FCadenceInputEntry Late = Entry;
	Late.TriggerEventMask = NewLevelEvents | NewEdges;
	KeepLateOwnerInput(SourcePlayerId, *Ring, MoveTemp(Late), LastAppliedFrame);

	if (GCadenceDebugLogServerInput != 0)
	{
		UE_CADENCE_LOG(Log, "[server] late input %ls pid=%d sf=%llu lastApplied=%llu events=%ls -> kept for the next applied frame",
			*GetNameSafe(Action), SourcePlayerId, (unsigned long long)ServerFrame, (unsigned long long)LastAppliedFrame, *UE::Input::LexToString(Entry.TriggerEventMask));
	}
	return true;
}

void UCadenceInputSubsystem::KeepLateOwnerInput(int32 SourcePlayerId, FActionRing& Ring, FCadenceInputEntry&& Late, uint64 KeptAtFrame)
{
	Late.SubStepFraction = 0.0f;
	Late.SubStepParts.Reset();
	if (Ring.LateOwnerInputAfter.IsSet())
	{
		MergeLaterOwnerEntry(Ring.LateOwnerInputAfter.GetValue(), Late);
	}
	else if (Ring.LateOwnerInput.IsSet() && NeedsOwnFrameAfter(Ring.LateOwnerInput.GetValue(), Late))
	{
		Ring.LateOwnerInputAfter = MoveTemp(Late);
	}
	else if (Ring.LateOwnerInput.IsSet())
	{
		MergeLaterOwnerEntry(Ring.LateOwnerInput.GetValue(), Late);
	}
	else
	{
		Ring.LateOwnerInput = MoveTemp(Late);
		Ring.LateOwnerInputKeptAt = KeptAtFrame;
		SourceBuffers.FindChecked(SourcePlayerId).bMayHoldLateOwnerInput = true;
	}
}

void UCadenceInputSubsystem::CarryOverAgeInput(int32 SourcePlayerId, uint64 ServerFrame, const UInputAction* Action, const FCadenceInputEntry& Entry)
{
	/** Edges only: with no applied record that old to hold a level against, the server's own held level sent back by the owner would count as a press. */
	const ETriggerEvent Edges = Entry.TriggerEventMask & EdgeEvents;
	if (Edges == ETriggerEvent::None || LastServerAppliedFrame == TNumericLimits<uint64>::Max() || IsCumulativeAction(Action) || IsOwnerRaised(FSubStepLevelKey{ SourcePlayerId, Action }))
	{
		return;
	}
	FActionRing* Ring = FindOrAddRing(SourcePlayerId, Action);
	if (Ring == nullptr)
	{
		return;
	}
	/** The owner's window arrives oldest stamp first: a stamp before the newest seen is a re-send, whose edges were taken while it was the newest. */
	if (Ring->NewestOwnerStamp != TNumericLimits<uint64>::Max() && ServerFrame < Ring->NewestOwnerStamp)
	{
		return;
	}
	/** What the stamp already brought, in time or late, by whichever path it arrived: the applied records cannot say for a stamp this old, their slot is another frame's by now. */
	const ETriggerEvent Taken = (ServerFrame == Ring->NewestOwnerStamp) ? Ring->NewestOwnerEvents : ETriggerEvent::None;
	NoteOwnerStamp(*Ring, ServerFrame, Entry.TriggerEventMask);
	const ETriggerEvent NewEdges = Edges & ~Taken;
	if (NewEdges == ETriggerEvent::None)
	{
		return;
	}
	/** A press brings its level along; an end alone leaves the action idle. */
	const bool bStarts = EnumHasAnyFlags(NewEdges, ETriggerEvent::Started);
	const ETriggerEvent NewLevelEvents = bStarts ? (Entry.TriggerEventMask & LevelEvents & ~Taken) : ETriggerEvent::None;
	FCadenceInputEntry Late = bStarts ? Entry : MakeIdleEntry(Action);
	Late.TriggerEventMask = NewEdges | NewLevelEvents;
	KeepLateOwnerInput(SourcePlayerId, *Ring, MoveTemp(Late), LastServerAppliedFrame);

	if (GCadenceDebugLogServerInput != 0)
	{
		UE_CADENCE_LOG(Log, "[server] input older than the rings %ls pid=%d sf=%llu lastApplied=%llu edges=%ls -> kept for the next applied frame",
			*GetNameSafe(Action), SourcePlayerId, (unsigned long long)ServerFrame, (unsigned long long)LastServerAppliedFrame, *UE::Input::LexToString(NewEdges));
	}
}

void UCadenceInputSubsystem::LandLateOwnerInput(int32 SourcePlayerId, uint64 ServerFrame)
{
	FSourceBuffer* SourceBuffer = SourceBuffers.Find(SourcePlayerId);
	if (SourceBuffer == nullptr || !SourceBuffer->bMayHoldLateOwnerInput)
	{
		return;
	}
	SourceBuffer->bMayHoldLateOwnerInput = false;

	TArray<TPair<const UInputAction*, FCadenceInputEntry>, TInlineAllocator<4>> Landing;
	for (TPair<TObjectKey<const UInputAction>, FActionRing>& ActionPair : SourceBuffer->Actions)
	{
		FActionRing& Ring = ActionPair.Value;
		if (!Ring.LateOwnerInput.IsSet())
		{
			continue;
		}
		const UInputAction* Action = ActionPair.Key.ResolveObjectPtr();
		/** Kept while the player's input was not applied (no controller for a while): by now it is old news, not the player's input. */
		const int32 MaxHeldForward = GCadenceInputMaxHeldForwardFrames;
		const bool bStale = MaxHeldForward >= 0 && Ring.LateOwnerInputKeptAt != TNumericLimits<uint64>::Max() && ServerFrame > Ring.LateOwnerInputKeptAt + 1 + static_cast<uint64>(MaxHeldForward);
		/** The frame's own entry is the newer word: its level stands and the late edges fire with it, except an end before a press it starts or holds, which fired after that press would end it. */
		const FCadenceInputEntry* Own = (Action != nullptr && !bStale) ? ReadEntry(SourcePlayerId, ServerFrame, Action) : nullptr;
		if (Own != nullptr)
		{
			const bool bOwnHolds = EnumHasAnyFlags(Own->TriggerEventMask, ETriggerEvent::Started | LevelEvents) && !EnumHasAnyFlags(Own->TriggerEventMask, EndEvents);
			const ETriggerEvent Joining = bOwnHolds ? (EdgeEvents & ~EndEvents) : EdgeEvents;
			Ring.PendingLateEdges |= Ring.LateOwnerInput.GetValue().TriggerEventMask & Joining;
			/** What waited behind it is older than the frame's own entry as well: its edges join the same way, and it takes no later frame. */
			if (Ring.LateOwnerInputAfter.IsSet())
			{
				Ring.PendingLateEdges |= Ring.LateOwnerInputAfter.GetValue().TriggerEventMask & Joining;
				Ring.LateOwnerInputAfter.Reset();
			}
		}
		else if (Action != nullptr && !bStale)
		{
			Landing.Emplace(Action, MoveTemp(Ring.LateOwnerInput.GetValue()));
			Ring.bLateInputIsNewest = true;
		}
		Ring.LateOwnerInput.Reset();
		Ring.LateOwnerInputKeptAt = TNumericLimits<uint64>::Max();
		/** The entry that needed a frame of its own takes the next applied frame. */
		if (Ring.LateOwnerInputAfter.IsSet() && Action != nullptr && !bStale)
		{
			Ring.LateOwnerInput = MoveTemp(Ring.LateOwnerInputAfter);
			Ring.LateOwnerInputKeptAt = ServerFrame;
			SourceBuffer->bMayHoldLateOwnerInput = true;
		}
		Ring.LateOwnerInputAfter.Reset();
	}

	for (const TPair<const UInputAction*, FCadenceInputEntry>& Landed : Landing)
	{
		if (ForwardsOnAccept())
		{
			SourceBuffer->PendingAcceptForwards.Add(Landed.Key);
			SourceBuffer->NewestAcceptedOwnerFrame = (SourceBuffer->NewestAcceptedOwnerFrame == TNumericLimits<uint64>::Max()) ? ServerFrame : FMath::Max(SourceBuffer->NewestAcceptedOwnerFrame, ServerFrame);
		}
		IngestEntry(SourcePlayerId, ServerFrame, Landed.Key, Landed.Value);
	}
}

void UCadenceInputSubsystem::ForwardAcceptedInput(APlayerController* PC, int32 SourcePlayerId)
{
	if (!ForwardsOnAccept())
	{
		return;
	}
	UWorld* World = PC ? PC->GetWorld() : nullptr;
	UCadenceInputSubsystem* Buffer = World ? World->GetSubsystem<UCadenceInputSubsystem>() : nullptr;
	const UCadenceSubsystem* Cadence = World ? UCadenceSubsystem::GetActiveFor(World) : nullptr;
	if (Buffer != nullptr)
	{
		Buffer->FlushAcceptForwards(SourcePlayerId, Cadence ? Cadence->FindManagerForConnection(PC->GetNetConnection()) : nullptr, TOptional<uint64>());
	}
}

void UCadenceInputSubsystem::FlushAcceptForwards(int32 SourcePlayerId, const ACadenceClientManager* ExceptManager, TOptional<uint64> CompleteThrough)
{
	UE::Cadence::FCadencePerfScope FanOutScope(PerfCounters, UE::Cadence::EPerfPhase::InputFanOut);
	FSourceBuffer* SourceBuffer = SourceBuffers.Find(SourcePlayerId);
	if (SourceBuffer == nullptr || (SourceBuffer->PendingAcceptForwards.IsEmpty() && !CompleteThrough.IsSet()))
	{
		return;
	}
	UCadenceSubsystem* Cadence = UCadenceSubsystem::GetActiveFor(GetWorld());
	if (Cadence == nullptr || GCadenceInputReplicateToSimProxies == 0)
	{
		SourceBuffer->PendingAcceptForwards.Reset();
		return;
	}

	/** Each action's newest complete frames, the shape of the owner's own window: a lost forward is healed by the next one, and after the last one by the re-sends of the frames that follow. */
	const int32 ReplWindow = GetCadenceReplicationWindow();
	const uint64 WindowSpan = static_cast<uint64>(ReplWindow) - 1;
	const bool bRepeat = CompleteThrough.IsSet() && SourceBuffer->AcceptForwardRepeatUntil != TNumericLimits<uint64>::Max() && CompleteThrough.GetValue() <= SourceBuffer->AcceptForwardRepeatUntil;
	FCadenceNetInputBatch Batch;
	bool bAdvanced = false;
	for (const TPair<TObjectKey<const UInputAction>, FActionRing>& Pair : SourceBuffer->Actions)
	{
		const UInputAction* Action = Pair.Key.ResolveObjectPtr();
		const FActionRing& Ring = Pair.Value;
		if (Action == nullptr || Ring.NewestFrame == TNumericLimits<uint64>::Max() || Ring.NewestFrame == 0 || (!CompleteThrough.IsSet() && !SourceBuffer->PendingAcceptForwards.Contains(Pair.Key)))
		{
			continue;
		}
		/** The owner's newest stamp is still the step it is in: its later frames merge into the entry (a tap's release after its press), so it travels once the next stamp has arrived, or once the server applied it, which completes a last frame no newer stamp follows under a short window. */
		const uint64 Complete = CompleteThrough.IsSet() ? FMath::Min(CompleteThrough.GetValue(), Ring.NewestFrame) : Ring.NewestFrame - 1;
		uint64& ForwardedThrough = SourceBuffer->AcceptForwardedThrough.FindOrAdd(Pair.Key, TNumericLimits<uint64>::Max());
		const bool bNew = ForwardedThrough == TNumericLimits<uint64>::Max() || Complete > ForwardedThrough;
		if (!bNew && !bRepeat)
		{
			continue;
		}
		const uint64 Through = bNew ? Complete : ForwardedThrough;
		ForwardedThrough = Through;
		bAdvanced |= bNew;
		FCadenceNetInputActionWindow& Window = Batch.Windows.AddDefaulted_GetRef();
		Window.Action = Action;
		const uint64 Oldest = (Through > WindowSpan) ? (Through - WindowSpan) : 0;
		for (uint64 Frame = Oldest; Frame <= Through; ++Frame)
		{
			if (const FCadenceInputEntry* Entry = ReadEntry(SourcePlayerId, Frame, Action))
			{
				Window.Entries.Add(MakeNetEntry(Frame, *Entry, *Action));
			}
		}
		if (Window.Entries.IsEmpty())
		{
			Batch.Windows.Pop(EAllowShrinking::No);
		}
	}
	SourceBuffer->PendingAcceptForwards.Reset();

	Batch.TrimToWireLimits();
	if (!Batch.Windows.IsEmpty() && ensure(Batch.IsWithinWireLimits()))
	{
		Cadence->ServerFanOutProxyInput(SourcePlayerId, Batch, ExceptManager);
		if (bAdvanced)
		{
			SourceBuffer->AcceptForwardRepeatUntil = UCadenceSubsystem::GetCadenceServerFrameNumber(GetWorld()) + static_cast<uint64>(ReplWindow);
		}
	}
}

void UCadenceInputSubsystem::CarryLateEdges(int32 SourcePlayerId, uint64 ServerFrame, uint64 LastAppliedFrame, const UInputAction* Action, const FCadenceInputEntry& Entry)
{
	const ETriggerEvent Edges = Entry.TriggerEventMask & EdgeEvents;
	if (Edges == ETriggerEvent::None || LastAppliedFrame == TNumericLimits<uint64>::Max() || ServerFrame > LastAppliedFrame)
	{
		return;
	}

	/** An edge older than the hold-forward bound is dropped rather than fired long after the fact. */
	const int32 MaxHeldForward = GCadenceInputMaxHeldForwardFrames;
	if (MaxHeldForward >= 0 && (LastAppliedFrame - ServerFrame) > static_cast<uint64>(MaxHeldForward))
	{
		return;
	}

	FActionRing* Ring = FindOrAddRing(SourcePlayerId, Action);
	if (Ring == nullptr)
	{
		return;
	}
	LLM_SCOPE_BYTAG(Cadence_Input);
	EnsureAppliedSlots(*Ring);
	/** A ring this entry made has seen no stamp yet: its re-send past the hold-forward bound has to find the stamp known, or CarryLateInput takes it for new input. */
	NoteOwnerStamp(*Ring, ServerFrame, Entry.TriggerEventMask);

	/** No applied record means the action was new: that frame applied it as idle. */
	FFrameEntry& Slot = Ring->AppliedSlots[ServerFrame % Ring->AppliedSlots.Num()];
	if (Slot.Frame != ServerFrame)
	{
		Slot.Frame = ServerFrame;
		Slot.Entry = MakeIdleEntry(Action);
		Slot.CarriedLateEdges = ETriggerEvent::None;
	}

	/** Every redundant re-send of the late frame carries the same edges; only the first may. */
	const ETriggerEvent NewEdges = Edges & ~(Slot.Entry.TriggerEventMask | Slot.CarriedLateEdges);
	if (NewEdges == ETriggerEvent::None)
	{
		return;
	}
	Ring->PendingLateEdges |= NewEdges;
	Slot.CarriedLateEdges |= NewEdges;

	if (GCadenceDebugLogServerInput != 0)
	{
		UE_CADENCE_LOG(Log, "[server] late edge %ls pid=%d sf=%llu lastApplied=%llu edges=%ls -> carried to the next applied frame",
			*GetNameSafe(Action), SourcePlayerId, (unsigned long long)ServerFrame, (unsigned long long)LastAppliedFrame, *UE::Input::LexToString(NewEdges));
	}
}

void UCadenceInputSubsystem::ApplyServerInputToComponent(int32 SourcePlayerId, uint64 CadenceFrame, const TWeakObjectPtr<UEnhancedInputComponent>& Component, TArray<const UInputAction*>& BoundActionsScratch, bool bLog)
{
	if (!Component.IsValid())
	{
		return;
	}

	/** Read once per distinct action, not per binding, to avoid double-firing same-action multiple bindings. */
	GatherBoundActions(Component.Get(), BoundActionsScratch);
	for (const UInputAction* Action : BoundActionsScratch)
	{
		/** What a sink binds is what the server applies, so it is what clients must send. */
		AddServerInputSubscription(Action, AllTriggerEvents);

		/** Re-check: previous action's handler may have destroyed the pawn or component. */
		if (!Component.IsValid())
		{
			break;
		}

		/** Copied: the dispatch runs gameplay code. */
		const FCadenceInputEntry* AppliedPtr = FindAppliedEntry(SourcePlayerId, CadenceFrame, Action);
		if (AppliedPtr == nullptr)
		{
			continue;
		}
		const FCadenceInputEntry Applied = *AppliedPtr;

		const int32 NumFired = FireBuffered(Component.Get(), Action, Applied);
		if (bLog && NumFired > 0)
		{
			UE_CADENCE_LOG(Log, "[server] fire %ls on %ls pid=%d trigger=%ls delegates=%d value=%ls sf=%llu",
				*GetNameSafe(Action), *GetNameSafe(Component.Get()), SourcePlayerId, *UE::Input::LexToString(Applied.TriggerEventMask), NumFired,
				*Applied.Value.Get<FVector>().ToString(), (unsigned long long)CadenceFrame);
		}
	}
}

void UCadenceInputSubsystem::FireSimProxyInputForFrame(uint64 ClientFrame, const FCadenceStepSpan* Span, ECadenceRemoteInputOrder Order, int32 LocalPlayerId)
{
	check(IsInGameThread());
	UE::Cadence::FCadencePerfScope ApplyScope(PerfCounters, UE::Cadence::EPerfPhase::InputApply);

	if (GCadenceInputEnable == 0)
	{
		return;
	}

	if (GetWorld() == nullptr)
	{
		return;
	}

	PruneApplyContexts();

	const bool bLog = GCadenceDebugLogSimProxyInput != 0;

	/** The present: what this frame's heartbeats are dated by and what the next frame's replay judges the known instant from. */
	if (Span != nullptr)
	{
		PresentHeadInstant = Span->End;
	}

	TArray<TWeakObjectPtr<APlayerState>> SourceStates;
	SnapshotPlayerStates(SourceStates);

	TArray<const UInputAction*> BoundActions;
	FCadenceInputSinks Sinks;
	for (const TWeakObjectPtr<APlayerState>& PSWeak : SourceStates)
	{
		const APlayerState* PS = PSWeak.Get();
		if (!IsInputSourcePlayer(PS))
		{
			continue;
		}
		const int32 SourcePlayerId = PS->GetPlayerId();
		/** Our own players' input is processed locally; only other players' input fires from the ring. */
		if (IsLocalSourcePlayerId(SourcePlayerId))
		{
			continue;
		}

		/** The sinks of every player fire before the local player's input, where a pawn's own tick finds them; the listeners fire on the local input's side their player's id puts them on. */
		const bool bFireSinks = Order != ECadenceRemoteInputOrder::AfterLocal;
		const bool bFireListeners = Order == ECadenceRemoteInputOrder::All || ((SourcePlayerId < LocalPlayerId) == (Order == ECadenceRemoteInputOrder::BeforeLocal));
		if (!bFireSinks && !bFireListeners)
		{
			continue;
		}

		/** Edges fire from where the last forward span ended, within a step of this one: a gap between spans loses no edge and an overlap fires none twice. */
		FCadenceStepSpan SourceSpan;
		if (Span != nullptr)
		{
			SourceSpan = *Span;
			const FSourceBuffer* SourceBuffer = SourceBuffers.Find(SourcePlayerId);
			const double LastEnd = SourceBuffer ? SourceBuffer->LastForwardSpanEnd : -1.0;
			if (LastEnd >= 0.0 && LastEnd < Span->End && FMath::Abs(Span->Start - LastEnd) <= 1.0)
			{
				SourceSpan.EdgesFrom = LastEnd;
			}
		}
		const FCadenceStepSpan* SpanForSource = (Span != nullptr) ? &SourceSpan : nullptr;

		if (bFireSinks)
		{
			/** What arrived late for this frame, staged once so the sink path and the listener path fire it from the same entry. */
			StageLateInput(SourcePlayerId, ClientFrame);

			/** Gathered before any dispatch: a fired handler can change the player state's components. */
			Sinks.Reset();
			GatherInputSinks(*PS, ECadenceInputPass::Observer, /*bIncludePawn*/ true, Sinks);
			for (const TWeakObjectPtr<UEnhancedInputComponent>& Sink : Sinks)
			{
				ApplyRemoteInputToComponent(SourcePlayerId, ClientFrame, Sink, BoundActions, TEXT("[simproxy]"), bLog, /*bRecordApplied*/ true, SpanForSource);
			}
		}
		if (!bFireListeners)
		{
			continue;
		}

		/** A handler may have destroyed the player state. */
		if (const APlayerState* LivePS = PSWeak.Get())
		{
			FireRemoteInputToListeners(*LivePS, SourcePlayerId, ClientFrame, /*bRecordApplied*/ true, TEXT("[simproxy]"), bLog, SpanForSource);
		}

		/** Noted once the listeners fired: until then the span's edges still begin where the last frame's ended. */
		if (FSourceBuffer* SourceBuffer = SourceBuffers.Find(SourcePlayerId))
		{
			/** The newest step this pass resolved, which a stale release compares its first firing against. */
			SourceBuffer->LastForwardRingFrame = (Span != nullptr) ? static_cast<uint64>(FMath::Max<int64>(0, FMath::CeilToInt64(Span->End) - 1)) : ToRingFrame(SourcePlayerId, ClientFrame);
			SourceBuffer->LastForwardSpanEnd = (Span != nullptr) ? Span->End : -1.0;
		}
	}
}

void UCadenceInputSubsystem::SnapshotPlayerStates(TArray<TWeakObjectPtr<APlayerState>>& OutStates) const
{
	OutStates.Reset();
	const UWorld* World = GetWorld();
	const AGameStateBase* GameState = World ? World->GetGameState() : nullptr;
	if (GameState == nullptr)
	{
		return;
	}

	OutStates.Reserve(GameState->PlayerArray.Num());
	for (APlayerState* PS : GameState->PlayerArray)
	{
		if (PS != nullptr)
		{
			OutStates.Add(PS);
		}
	}
}

void UCadenceInputSubsystem::GatherInputSinks(const APlayerState& PS, ECadenceInputPass Pass, bool bIncludePawn, FCadenceInputSinks& OutSinks)
{
	/** Our own pawn is AutonomousProxy on a client and locally controlled on a listen server: its input stack drives it. */
	APawn* Pawn = bIncludePawn ? PS.GetPawn() : nullptr;
	const bool bRemotePawn = Pawn != nullptr
		&& ((Pass == ECadenceInputPass::Server) ? !Pawn->IsLocallyControlled() : (Pawn->GetLocalRole() == ROLE_SimulatedProxy));
	if (bRemotePawn)
	{
		const FApplyTarget Target = ResolveApplyTarget(PS.GetPlayerId(), Pawn);
		if (Target.IsUsable())
		{
			OutSinks.Add(Target.InputComponent);
		}
	}

	/** A remote controller processes no local input, so a component it owns off the input stack exists only to receive this player's input, such as a receiver another plugin adds. */
	const APlayerController* PC = PS.GetPlayerController();
	if (Pass == ECadenceInputPass::Server && PC != nullptr && !PC->IsLocalController())
	{
		TInlineComponentArray<UEnhancedInputComponent*> ControllerComponents(PC);
		for (UEnhancedInputComponent* Component : ControllerComponents)
		{
			if (Component != PC->InputComponent.Get() && !PC->IsInputComponentInStack(Component))
			{
				OutSinks.Add(Component);
			}
		}
	}

	GatherInputReceivers(&PS, OutSinks);
}

void UCadenceInputSubsystem::ApplyRemoteInputToComponent(int32 SourcePlayerId, uint64 LocalFrame, const TWeakObjectPtr<UEnhancedInputComponent>& Component, TArray<const UInputAction*>& BoundActionsScratch, const TCHAR* Tag, bool bLog, bool bRecordApplied, const FCadenceStepSpan* Span)
{
	if (!Component.IsValid())
	{
		return;
	}

	GatherBoundActions(Component.Get(), BoundActionsScratch);
	for (const UInputAction* Action : BoundActionsScratch)
	{
		/** Re-check: previous action's handler may have destroyed the pawn or component. */
		if (!Component.IsValid())
		{
			break;
		}

		/** One policy for forward and replay: real input if available, else hold the newest level forward; a resim improves on the forward pass if newer input has arrived since. */
		const uint64 RingFrame = (Span != nullptr) ? static_cast<uint64>(FMath::FloorToInt64(FMath::Max(Span->Start, 0.0))) : ToRingFrame(SourcePlayerId, LocalFrame);
		uint64 AppliedFrame = RingFrame;
		FCadenceInputEntry Entry;
		float DecayScale = 1.0f;
		/** SimProxyDecay.Model 0: only a replay decays a held level, so the forward pass records it undecayed. Model 1: both decay it, and the record holds the decayed value. */
		bool bResolved = (Span != nullptr)
			? ResolveInputOverSpan(SourcePlayerId, Action, *Span, /*bDecayHeld*/ !bRecordApplied, Entry, &DecayScale)
			: ResolveInputForFrame(SourcePlayerId, LocalFrame, Action, ECadenceInputExtrapolation::Unbounded, Entry, AppliedFrame, /*bDecayHeld*/ !bRecordApplied, &DecayScale);
		if (!bResolved)
		{
			Entry = MakeIdleEntry(Action);
		}

		/** Recorded even when nothing fired: idle is a prediction too, and a late press must be caught as much as a late release. */
		if (bRecordApplied)
		{
			if (Span != nullptr)
			{
				RecordAppliedOverSpan(SourcePlayerId, Action, *Span);
			}
			else
			{
				RecordAppliedPrediction(SourcePlayerId, Action, RingFrame, Entry);
			}
			/** Late forwarded events fire once, merged into this frame's entry; the applied slot above keeps only this frame's prediction. */
			if (MergeStagedLateInput(SourcePlayerId, Action, LocalFrame, Entry))
			{
				bResolved = true;
			}
		}

		if (!bResolved)
		{
			continue;
		}

		const int32 NumFired = FireBuffered(Component.Get(), Action, Entry);
		if (!bRecordApplied)
		{
			DropCarriedInputResimulated(SourcePlayerId, Action, RingFrame, Span, Entry);
		}
		if (bLog && NumFired > 0)
		{
			/** sf = server frame mapping (a span's start when weighted); applied_sf = entry origin; stale = held-forward frames; decay = scale a resim applied to a held level. */
			UE_CADENCE_LOG(Log, "%ls fire %ls on %ls pid=%d trigger=%ls delegates=%d value=%ls lf=%llu sf=%llu applied_sf=%llu stale=%llu decay=%.2f span=%.3f..%.3f",
				Tag, *GetNameSafe(Action), *GetNameSafe(Component.Get()), SourcePlayerId, *UE::Input::LexToString(Entry.TriggerEventMask), NumFired, *Entry.Value.Get<FVector>().ToString(),
				LocalFrame, RingFrame, AppliedFrame, (RingFrame > AppliedFrame) ? (RingFrame - AppliedFrame) : 0, DecayScale, Span ? Span->EdgesStart() : 0.0, Span ? Span->End : 0.0);
		}
	}
}

void UCadenceInputSubsystem::FireRemoteInputToListeners(const APlayerState& SourcePS, int32 SourcePlayerId, uint64 LocalFrame, bool bRecordApplied, const TCHAR* Tag, bool bLog, const FCadenceStepSpan* Span)
{
	if (!OnClientRemoteInputFired.IsBound())
	{
		return;
	}

	/** Snapshotted: a listener runs gameplay code that can add actions and reallocate the rings. */
	TArray<const UInputAction*> Actions;
	GatherSourceActions(SourcePlayerId, Actions);
	const TWeakObjectPtr<const APlayerState> WeakPS(&SourcePS);
	for (const UInputAction* Action : Actions)
	{
		/** The same policy as the sink path: the real entry, else the newest level held forward, with the same decay. */
		const uint64 RingFrame = (Span != nullptr) ? static_cast<uint64>(FMath::FloorToInt64(FMath::Max(Span->Start, 0.0))) : ToRingFrame(SourcePlayerId, LocalFrame);
		uint64 AppliedFrame = RingFrame;
		FCadenceInputEntry Entry;
		float DecayScale = 1.0f;
		bool bResolved = (Span != nullptr)
			? ResolveInputOverSpan(SourcePlayerId, Action, *Span, /*bDecayHeld*/ !bRecordApplied, Entry, &DecayScale)
			: ResolveInputForFrame(SourcePlayerId, LocalFrame, Action, ECadenceInputExtrapolation::Unbounded, Entry, AppliedFrame, /*bDecayHeld*/ !bRecordApplied, &DecayScale);
		if (!bResolved)
		{
			Entry = MakeIdleEntry(Action);
		}

		if (bRecordApplied)
		{
			if (FActionRing* Ring = FindOrAddRing(SourcePlayerId, Action))
			{
				if (Span != nullptr)
				{
					RecordAppliedOverSpan(SourcePlayerId, Action, *Span);
				}
				else
				{
					RecordAppliedPrediction(SourcePlayerId, Action, RingFrame, Entry);
				}
				Ring->ResimulatedFromFrame = TNumericLimits<uint64>::Max();

				/** Late forwarded events fire once, merged into this frame's entry, the same entry the sink path fired. The applied slot above keeps only this frame's prediction. */
				if (MergeStagedLateInput(SourcePlayerId, Action, LocalFrame, Entry))
				{
					bResolved = true;
				}
			}
		}
		else if (FActionRing* Ring = FindOrAddRing(SourcePlayerId, Action))
		{
			/** This resim replays the frames it was queued for, so clear the mark now. Under the variable frame the next forward apply can be a physics step away, and input that arrives after this resim must be carried again. */
			Ring->ResimulatedFromFrame = TNumericLimits<uint64>::Max();
		}

		if (!bResolved)
		{
			continue;
		}

		int32 NumFired = 0;
		for (const ETriggerEvent Event : FiringOrder)
		{
			if (!EnumHasAnyFlags(Entry.TriggerEventMask, Event))
			{
				continue;
			}
			const APlayerState* PS = WeakPS.Get();
			if (PS == nullptr)
			{
				return;
			}
			OnClientRemoteInputFired.Broadcast(*PS, Action, Event, Entry, LocalFrame, !bRecordApplied);
			++NumFired;
		}
		if (!bRecordApplied)
		{
			DropCarriedInputResimulated(SourcePlayerId, Action, RingFrame, Span, Entry);
		}
		if (bLog && NumFired > 0)
		{
			UE_CADENCE_LOG(Log, "%ls fire %ls to listeners pid=%d trigger=%ls events=%d value=%ls lf=%llu sf=%llu applied_sf=%llu stale=%llu decay=%.2f span=%.3f..%.3f",
				Tag, *GetNameSafe(Action), SourcePlayerId, *UE::Input::LexToString(Entry.TriggerEventMask), NumFired, *Entry.Value.Get<FVector>().ToString(),
				LocalFrame, RingFrame, AppliedFrame, (RingFrame > AppliedFrame) ? (RingFrame - AppliedFrame) : 0, DecayScale, Span ? Span->EdgesStart() : 0.0, Span ? Span->End : 0.0);
		}
	}
}

namespace
{
	/** Replay filter shared by the pawn and controller paths: only delegates bound on components owned by something this resim rewound (the pawn, a replayed actor), the controller or its player state (receivers its owner pushed); UI, menu and other stack components never re-fire. */
	static bool IsResimulableRecord(const FCadenceInputEventRecord& EventRecord, const APlayerController* PC, const APlayerState* PS, const APawn* Pawn, TConstArrayView<UObject*> ResimObjects)
	{
		const UInputComponent* Component = EventRecord.InputComponent.Get();
		const AActor* Owner = Component ? Component->GetOwner() : nullptr;
		if (Owner == nullptr)
		{
			return false;
		}
		if (Owner == PC || Owner == PS || (Pawn != nullptr && Owner == Pawn))
		{
			return true;
		}
		for (const UObject* Object : ResimObjects)
		{
			if (Object == Owner)
			{
				return true;
			}
		}
		return false;
	}
}

void UCadenceInputSubsystem::FireResimInputForPlayer(const FCadenceResimPlayer& ResimPlayer, uint64 LocalFrame, TConstArrayView<UObject*> ResimObjects, const FCadenceStepSpan* Span, ECadenceRemoteInputOrder Order, int32 LocalPlayerId)
{
	check(IsInGameThread());
	UE::Cadence::FCadencePerfScope RefireScope(PerfCounters, UE::Cadence::EPerfPhase::InputRefire);

	const APlayerState* PS = ResimPlayer.Player.Get();
	if (GCadenceInputEnable == 0 || GetWorld() == nullptr || !IsInputSourcePlayer(PS))
	{
		/** Unregistered or a bot: nothing is keyed under its id to replay. */
		return;
	}
	const int32 SourcePlayerId = PS->GetPlayerId();
	const bool bLog = GCadenceDebugLogResimInput != 0;

	/** The restored server state vouches for the input the server had applied through its instant: the level was known held through it. */
	if (Span != nullptr && Span->EdgesFrom >= 0.0 && GCadenceInputSimProxyDecayKnownAdvance != 0 && !IsLocalSourcePlayerId(SourcePlayerId))
	{
		if (FSourceBuffer* SourceBuffer = SourceBuffers.Find(SourcePlayerId))
		{
			DateKnownInstant(*SourceBuffer, Span->EdgesFrom);
		}
	}

	/** Resolved at head time; a pawn the player no longer possesses is not re-fired. */
	APawn* RewoundPawn = ResimPlayer.RewoundPawn.Get();
	if (RewoundPawn != nullptr && RewoundPawn != PS->GetPawn())
	{
		RewoundPawn = nullptr;
	}

	/** REMOTE: re-fire from the ring into the same sinks the forward sim-proxy apply uses, with its policy; never recorded as applied. */
	if (ResimPlayer.Mode == ECadenceResimInput::RemoteSinks)
	{
		/** The sinks the resim gathered when it chose this player, unless its pawn changed since or one of them was destroyed or re-owned: a component a handler adds mid-resim waits for the next resim's gather. */
		bool bSinksValid = ResimPlayer.SinkOwners.Num() == ResimPlayer.Sinks.Num();
		for (int32 Index = 0; bSinksValid && Index < ResimPlayer.Sinks.Num(); ++Index)
		{
			const UEnhancedInputComponent* Sink = ResimPlayer.Sinks[Index].Get();
			bSinksValid = Sink != nullptr && Sink->GetOwner() == ResimPlayer.SinkOwners[Index].Get();
		}
		FCadenceInputSinks GatheredSinks;
		const FCadenceInputSinks* Sinks = &ResimPlayer.Sinks;
		if (!ResimPlayer.bSinksGathered || !bSinksValid || (RewoundPawn != nullptr) != ResimPlayer.RewoundPawn.IsValid())
		{
			GatherInputSinks(*PS, ECadenceInputPass::Observer, /*bIncludePawn*/ RewoundPawn != nullptr, GatheredSinks);
			Sinks = &GatheredSinks;
		}
		if (bLog)
		{
			UE_CADENCE_LOG(Log, "[resim] replay pid=%d role=simproxy lf=%llu sinks=%d pawn=%ls",
				SourcePlayerId, (unsigned long long)LocalFrame, Sinks->Num(), RewoundPawn ? TEXT("yes") : TEXT("no"));
		}

		/** As the forward pass: the sinks before the local player's input, the listeners on the side of it their player's id puts them on. */
		TArray<const UInputAction*> BoundActions;
		for (const TWeakObjectPtr<UEnhancedInputComponent>& Sink : *Sinks)
		{
			if (Order != ECadenceRemoteInputOrder::AfterLocal)
			{
				ApplyRemoteInputToComponent(SourcePlayerId, LocalFrame, Sink, BoundActions, TEXT("[resim] role=simproxy"), bLog, /*bRecordApplied*/ false, Span);
			}
		}

		const bool bFireListeners = Order == ECadenceRemoteInputOrder::All || ((SourcePlayerId < LocalPlayerId) == (Order == ECadenceRemoteInputOrder::BeforeLocal));
		if (const APlayerState* LivePS = bFireListeners ? ResimPlayer.Player.Get() : nullptr)
		{
			FireRemoteInputToListeners(*LivePS, SourcePlayerId, LocalFrame, /*bRecordApplied*/ false, TEXT("[resim] role=simproxy"), bLog, Span);
		}
		return;
	}

	/** LOCAL: replay from the recorder (reproduces the frame exactly); the ring is for wire input only. */
	const APlayerController* PC = PS->GetPlayerController();
	UCadencePlayerInput* Recorder = (PC != nullptr && PC->IsLocalController()) ? Cast<UCadencePlayerInput>(PC->PlayerInput) : nullptr;
	if (Recorder == nullptr)
	{
		/** Without UCadencePlayerInput a recorder outside Cadence may hold the frame; else nothing was recorded and nothing replays. */
		if (PC != nullptr && PC->IsLocalController() && OnResimLocalInput.IsBound())
		{
			OnResimLocalInput.Broadcast(*PC, LocalFrame, LocalFrame, ResimPlayer.Mode);
		}
		return;
	}

	/** Without a rewound pawn its bindings stay out of the filter: they would move a pawn this resim did not restore. */
	const APawn* FilterPawn = (ResimPlayer.Mode == ECadenceResimInput::LocalFullRecord) ? RewoundPawn : nullptr;
	const bool bResimulated = Recorder->ResimulateFrame(LocalFrame, [PC, PS, FilterPawn, ResimObjects](const FCadenceInputEventRecord& EventRecord)
		{
			return IsResimulableRecord(EventRecord, PC, PS, FilterPawn, ResimObjects);
		});
	if (bLog)
	{
		UE_CADENCE_LOG(Log, "[resim] replay pid=%d role=%ls lf=%llu %ls",
			SourcePlayerId, (ResimPlayer.Mode == ECadenceResimInput::LocalFullRecord) ? TEXT("auto") : TEXT("auto-controller"),
			(unsigned long long)LocalFrame,
			bResimulated ? TEXT("(recorded)") : TEXT("(NO RECORD - older than the recorder's buffer, or never recorded)"));
	}
}

void UCadenceInputSubsystem::GatherInputReceivers(const APlayerState* PS, FCadenceInputSinks& OutReceivers)
{
	if (PS == nullptr)
	{
		return;
	}

	/** The owning machine pushes its receivers on the controller's stack, where its own input processing reaches them; a remote player has no controller here. */
	const APlayerController* PC = PS->GetPlayerController();
	TInlineComponentArray<UEnhancedInputComponent*> StateComponents(PS);
	for (UEnhancedInputComponent* Component : StateComponents)
	{
		if (PC == nullptr || !PC->IsInputComponentInStack(Component))
		{
			OutReceivers.Add(Component);
		}
	}
}

bool UCadenceInputSubsystem::ForwardsOnAccept()
{
	return GCadenceInputForwardOnAccept != 0;
}

bool UCadenceInputSubsystem::ScheduleRemoteInput(const APlayerState& Source, const UInputAction& InputAction, const FVerseReplicatedInputEntry& Input)
{
	check(IsInGameThread());
	UE::Cadence::FCadencePerfScope IngestScope(PerfCounters, UE::Cadence::EPerfPhase::InputIngest);
	const UWorld* World = GetWorld();
	if (!IsInputEnabled() || Input.ServerFrame < 0 || !IsInputSourcePlayer(&Source) || UCadenceSubsystem::GetActiveFor(World) == nullptr)
	{
		return false;
	}

	/** The server forwards what a client sent without checking the event, and every forward carries exactly one, so anything else is not scheduled: as a mask it would fire several events and queue a resim on every frame. */
	const uint8 TriggerEventBits = static_cast<uint8>(Input.TriggerEvent);
	if (TriggerEventBits == 0 || !FMath::IsPowerOfTwo(TriggerEventBits) || Input.TriggerEvent > ETriggerEvent::Completed)
	{
		return false;
	}

	const int32 SourcePlayerId = Source.GetPlayerId();
	const uint64 ServerFrame = static_cast<uint64>(Input.ServerFrame);
	const EVerseForwardedInputFlags Flags = static_cast<EVerseForwardedInputFlags>(Input.ForwardFlags);
	FActionRing* Ring = FindOrAddRing(SourcePlayerId, &InputAction);
	if (Ring == nullptr)
	{
		return false;
	}
	LLM_SCOPE_BYTAG(Cadence_Input);

	/** A forward can repeat: a level repeat folds into itself, an amount must count once. */
	if (IsCumulativeAction(&InputAction) && Input.SendIndex != 0)
	{
		uint64& LastSendIndex = LastForwardedSendIndex.FindOrAdd(FSubStepLevelKey{ SourcePlayerId, &InputAction });
		if (Input.SendIndex <= LastSendIndex)
		{
			return true;
		}
		LastSendIndex = Input.SendIndex;
	}

	/** A release that the server made up only ends the held input. The server's Verse raised nothing for it, so a proxy raises nothing either. */
	FCadenceInputEntry Arrived = MakeIdleEntry(&InputAction);
	if (!EnumHasAnyFlags(Flags, EVerseForwardedInputFlags::SilentRelease))
	{
		Arrived.Value = FInputActionValue(InputAction.ValueType, Input.InputValue);
		Arrived.TriggerEventMask = Input.TriggerEvent;
		Arrived.ElapsedProcessedTime = Input.ElapsedTime;
		Arrived.ElapsedTriggeredTime = Input.ElapsedTime;
		Arrived.SubStepFraction = Input.GetStepFraction();
	}

	/** The server forwards each event of a frame on its own, so fold them into the frame's entry as a same-tick tap does. A repeat folds into itself. */
	FCadenceInputEntry Entry = Arrived;
	ETriggerEvent AlreadyArrived = ETriggerEvent::None;
	const FCadenceInputEntry* Existing = ReadEntry(SourcePlayerId, ServerFrame, &InputAction);
	if (Existing != nullptr)
	{
		AlreadyArrived = Existing->TriggerEventMask;
	}
	/** The owner's client frames become the step's parts as the server records them, so a replay integrates each; a repeat of an older frame only folds its events in. */
	FSubStepFrames& Frames = RemoteFrames.FindOrAdd(FSubStepLevelKey{ SourcePlayerId, &InputAction });
	const bool bFrameInOrder = !Frames.bHasFrame || ServerFrame > Frames.FrameNumber || (ServerFrame == Frames.FrameNumber && Input.ServerFrameFraction >= Frames.FrameFraction);
	/** The events of one client frame carry the frame's one amount: a later event of it adds its edge, not the amount again. */
	const bool bLaterEventOfFrame = IsCumulativeAction(&InputAction) && Frames.bHasFrame && Frames.FrameNumber == ServerFrame && Frames.FrameFraction == Input.ServerFrameFraction;
	if (CadenceIsSubStepInputEnabled() && bFrameInOrder)
	{
		Entry = MergeSubStepClientFrame(Frames, Existing, Arrived, ServerFrame, Input.ServerFrameFraction, Input.GetStepFraction(), IsCumulativeAction(&InputAction));
	}
	else if (Existing != nullptr)
	{
		Entry = *Existing;
		CadenceMergeInputEntry(Entry, Arrived, IsCumulativeAction(&InputAction));
	}

	/** Read the prediction before the check, because the check forgets it on a mispredict. */
	const FCadenceInputEntry* Predicted = FindAppliedEntry(SourcePlayerId, ServerFrame, &InputAction);
	const ETriggerEvent Fired = Predicted ? Predicted->TriggerEventMask : ETriggerEvent::None;

	/** ResolveInputForFrame fires nothing for the end of a level that staleness already ended, so that end is not a mispredict and is not carried. */
	FCadenceInputEntry Checked = Entry;
	if (IsSwallowedEnd(SourcePlayerId, ServerFrame, Entry.TriggerEventMask, &InputAction))
	{
		Checked.TriggerEventMask &= ~EndEvents;
	}
	CheckRemoteInputMispredict(SourcePlayerId, ServerFrame, &InputAction, Checked);
	IngestEntry(SourcePlayerId, ServerFrame, &InputAction, Entry);

	/** A start this frame brings supersedes an end carried from a frame before it. */
	if (Ring->PendingLateInput.IsSet() && EnumHasAnyFlags(Entry.TriggerEventMask, ETriggerEvent::Started) && ServerFrame > Ring->PendingLateInputFrame)
	{
		Ring->PendingLateInput.GetValue().TriggerEventMask &= ~EndEvents;
		if (Ring->PendingLateInput.GetValue().TriggerEventMask == ETriggerEvent::None)
		{
			Ring->PendingLateInput.Reset();
		}
	}

	/** The forward pass is usually past this frame already. Carry what it did not fire there, and raise it once with the next forward frame, as VerseInput raises a forward when it arrives.
	 *  A resim queued from this frame or an earlier one replays the whole entry instead, with the events already carried, so drop the carry. */
	ETriggerEvent Missed = Checked.TriggerEventMask & Arrived.TriggerEventMask & ~(AlreadyArrived | Fired);
	/** A cumulative amount is a new one whenever it is not a repeat (dropped above by its send index): its Triggered is missed even where the frame already fired one for an earlier amount. */
	if (IsCumulativeAction(&InputAction) && Arrived.Value.IsNonZero() && !bLaterEventOfFrame)
	{
		Missed |= Arrived.TriggerEventMask & ETriggerEvent::Triggered;
	}
	const uint64 CurrentFrame = ToRingFrame(SourcePlayerId, UCadenceSubsystem::GetCadenceFrameNumber(World));

	/** A later frame already ended this activation: carrying its Started or level now would begin it again after its end. */
	if (EnumHasAnyFlags(Missed, ETriggerEvent::Started | LevelEvents) && HasEntryBetween(*Ring, ServerFrame, CurrentFrame, EndEvents))
	{
		Missed &= ~(ETriggerEvent::Started | LevelEvents);
	}

	/** The end edges travel on their own: the replay this frame queued fires edges only from the restored state's instant, which the state the release's frame produced lies past. */
	const ETriggerEvent MissedEnds = Missed & EndEvents;
	Missed &= ~MissedEnds;
	if (ServerFrame >= Ring->ResimulatedFromFrame)
	{
		/** The replay delivers the level and the start; a carried end edge stays, with no level of its own. */
		if (Ring->PendingLateInput.IsSet())
		{
			FCadenceInputEntry& Pending = Ring->PendingLateInput.GetValue();
			Pending.TriggerEventMask &= EndEvents;
			if (Pending.TriggerEventMask == ETriggerEvent::None)
			{
				Ring->PendingLateInput.Reset();
			}
			else
			{
				Pending.Value = FInputActionValue(Pending.Value.GetValueType(), FVector::ZeroVector);
				Ring->CarriedAmounts.Reset();
			}
		}
	}
	else if (Missed != ETriggerEvent::None && ServerFrame <= CurrentFrame)
	{
		FCadenceInputEntry Late = Arrived;
		Late.TriggerEventMask = Missed;
		if (bLaterEventOfFrame)
		{
			Late.Value = FInputActionValue(Late.Value.GetValueType(), FVector::ZeroVector);
		}
		Ring->NoteCarriedFrame(ServerFrame, Ring->PendingLateInput.IsSet(), Arrived.SubStepFraction, IsCumulativeAction(&InputAction) ? Late.Value.Get<FVector>() : FVector::ZeroVector);
		if (Ring->PendingLateInput.IsSet())
		{
			CadenceMergeInputEntry(Ring->PendingLateInput.GetValue(), Late, IsCumulativeAction(&InputAction));
		}
		else
		{
			Ring->PendingLateInput = Late;
		}
	}
	if (ServerFrame <= CurrentFrame)
	{
		CarryLateEndEdges(SourcePlayerId, ServerFrame, &InputAction, MissedEnds, Arrived);
	}

	/** A level that the owner does not stream, such as the Triggered of a Pressed trigger, happens once. An idle next frame stops the hold until the server forwards more. */
	if (EnumHasAnyFlags(Arrived.TriggerEventMask, LevelEvents) && !EnumHasAnyFlags(Flags, EVerseForwardedInputFlags::Streaming) && ReadEntry(SourcePlayerId, ServerFrame + 1, &InputAction) == nullptr)
	{
		IngestEntry(SourcePlayerId, ServerFrame + 1, &InputAction, MakeIdleEntry(&InputAction));
	}
	return true;
}

bool UCadenceInputSubsystem::GetLocalInputStepFraction(const UWorld& World, float& OutFraction)
{
	if (!CadenceIsSubStepInputEnabled() || !MapLocalFrameToStepFractionHook.IsBound() || UCadenceSubsystem::GetActiveFor(&World) == nullptr)
	{
		return false;
	}
	return MapLocalFrameToStepFractionHook.Execute(UCadenceSubsystem::GetCadenceFrameNumber(&World), OutFraction);
}

bool UCadenceInputSubsystem::ScheduleOwnerInput(const APlayerState& Source, const UInputAction& InputAction, const FVerseReplicatedInputEntry& Input, UCadenceInputReplicationComponent& Raiser)
{
	check(IsInGameThread());
	UE::Cadence::FCadencePerfScope IngestScope(PerfCounters, UE::Cadence::EPerfPhase::InputIngest);
	const UWorld* World = GetWorld();
	/** An entry with no stamp (its owner knew no server frame for it) is taken at the server's own step, so the bounds and the validation below judge it as they judge a stamped one. */
	const uint64 StepForUnstamped = (Input.ServerFrame < 0) ? UCadenceSubsystem::GetCadenceServerFrameNumber(World) : 0;
	if (StepForUnstamped > 0 && StepForUnstamped <= static_cast<uint64>(MAX_int32))
	{
		FVerseReplicatedInputEntry Stamped = Input;
		Stamped.ServerFrame = static_cast<int32>(StepForUnstamped);
		Stamped.ServerFrameFraction = 0;
		return ScheduleOwnerInput(Source, InputAction, Stamped, Raiser);
	}
	if (!IsInputEnabled() || !CadenceIsSubStepInputEnabled() || Input.ServerFrame < 0 || !IsInputSourcePlayer(&Source)
		|| UCadenceSubsystem::GetActiveFor(World) == nullptr || !UCadenceSubsystem::IsVariableFrame(World))
	{
		return false;
	}

	const int32 SourcePlayerId = Source.GetPlayerId();

	/** The ring reaches MaxInputFrameLead steps ahead of the server: a stamp past that is held at the reach, as the component's own clamp does, since the slot it names would alias a live one; one older than the ring is raised late and not stored. */
	FVerseReplicatedInputEntry Accepted = Input;
	const uint64 CurrentStep = UCadenceSubsystem::GetCadenceServerFrameNumber(World);
	if (CurrentStep > 0 && static_cast<uint64>(Accepted.ServerFrame) > CurrentStep + static_cast<uint64>(GetMaxInputFrameLead()))
	{
		Accepted.ServerFrame = static_cast<int32>(CurrentStep + static_cast<uint64>(GetMaxInputFrameLead()));
	}
	/** The bounds the Cadence flow applies at its ingest: an entry the server will not apply reaches nobody, and the owner hears that its prediction stands on nothing; an event the bounds leave without a trigger bit is one the server applies nothing for. */
	uint8 TriggerMask = static_cast<uint8>(Accepted.TriggerEvent);
	float ElapsedTriggered = Accepted.ElapsedTime;
	if (!SanitizeClientInput(InputAction, Accepted.InputValue, TriggerMask, Accepted.ElapsedTime, ElapsedTriggered) || TriggerMask == 0)
	{
		Raiser.Server_PatchOwnerInput(&InputAction, MakeRejectedVerseEntry(Accepted));
		return true;
	}
	Accepted.TriggerEvent = static_cast<ETriggerEvent>(TriggerMask);
	FOwnerRaiser& Owner = OwnerRaisers.FindOrAdd(FSubStepLevelKey{ SourcePlayerId, &InputAction });
	Owner.Component = &Raiser;
	/** This path raises the action's late input itself: what Cadence's own window kept or carried of it for the next frame, having arrived before this path first spoke for the action, would raise it a second time. */
	if (FSourceBuffer* WireBuffer = SourceBuffers.Find(SourcePlayerId))
	{
		if (FActionRing* WireRing = WireBuffer->Actions.Find(&InputAction))
		{
			WireRing->LateOwnerInput.Reset();
			WireRing->LateOwnerInputAfter.Reset();
			WireRing->LateOwnerInputKeptAt = TNumericLimits<uint64>::Max();
			WireRing->PendingLateEdges = (GCadenceInputApplyLateInput != 0) ? ETriggerEvent::None : WireRing->PendingLateEdges;
		}
	}
	const uint64 StampedFrame = static_cast<uint64>(Accepted.ServerFrame);
	const uint8 StampedFraction = Accepted.ServerFrameFraction;
	/** A frame taken after the one before it stands where another frame may be stamped: that one is a later frame, not the same one. */
	const bool bLastFrameMoved = Owner.bHasFrame && (Owner.StampedFrameNumber != Owner.FrameNumber || Owner.StampedFrameFraction != Owner.FrameFraction);
	if (Owner.bHasFrame && StampedFrame == Owner.StampedFrameNumber && StampedFraction == Owner.StampedFrameFraction)
	{
		/** Another event of the client frame that arrived last: it is where that frame was taken. */
		Accepted.ServerFrame = static_cast<int32>(Owner.FrameNumber);
		Accepted.ServerFrameFraction = Owner.FrameFraction;
	}
	else if (Owner.bHasFrame && (StampedFrame < Owner.FrameNumber || (StampedFrame == Owner.FrameNumber && StampedFraction < Owner.FrameFraction + (bLastFrameMoved ? 1 : 0))))
	{
		/** The owner's frames arrive in the order it made them: one stamped before the frame that arrived last (its tick offset moved back, or the clamp above) takes the instant after that frame's, inside the lead. */
		const bool bNextFraction = Owner.FrameFraction < MAX_uint8;
		const bool bNextStep = !bNextFraction && (CurrentStep == 0 || Owner.FrameNumber < CurrentStep + static_cast<uint64>(GetMaxInputFrameLead()));
		Accepted.ServerFrame = static_cast<int32>(Owner.FrameNumber + (bNextStep ? 1 : 0));
		Accepted.ServerFrameFraction = bNextFraction ? static_cast<uint8>(Owner.FrameFraction + 1) : (bNextStep ? static_cast<uint8>(0) : Owner.FrameFraction);
	}
	const uint64 ServerFrame = static_cast<uint64>(Accepted.ServerFrame);
	const float Fraction = Accepted.GetStepFraction();
	const bool bCumulative = IsCumulativeAction(&InputAction);
	const double CumulativeBound = bCumulative ? CumulativeStepBound(&InputAction) : 0.0;
	/** One event as the frame entry the Cadence Input client would have recorded, for the project's validation to judge as it judges the Cadence flow's entries. */
	auto MakeEvent = [&InputAction, &Accepted]()
	{
		FCadenceInputEntry Event = MakeIdleEntry(&InputAction);
		Event.Value = FInputActionValue(InputAction.ValueType, Accepted.InputValue);
		Event.TriggerEventMask = Accepted.TriggerEvent;
		Event.ElapsedProcessedTime = Accepted.ElapsedTime;
		Event.ElapsedTriggeredTime = Accepted.ElapsedTime;
		return Event;
	};
	/** The owner hears back only when the server changed what it sent: its prediction stands otherwise. A Boolean is compared by level, since the owner keeps its analog value. */
	auto Changed = [&Input, &Accepted, &InputAction]()
	{
		const bool bValueChanged = InputAction.ValueType == EInputActionValueType::Boolean
			? GetBooleanLevel(Accepted.InputValue) != GetBooleanLevel(Input.InputValue)
			: !Accepted.InputValue.Equals(Input.InputValue, UE_KINDA_SMALL_NUMBER);
		return bValueChanged || Accepted.ServerFrame != Input.ServerFrame || Accepted.TriggerEvent != Input.TriggerEvent;
	};
	/** The arrival of an event the validation let through is a slack sample; one the server refuses says nothing about the buffer. */
	auto NoteArrival = [this, SourcePlayerId, ServerFrame](bool bInTimeInAppliedStep)
	{
		FSourceBuffer* Arrived = SourceBuffers.Find(SourcePlayerId);
		if (Arrived == nullptr)
		{
			return;
		}
		/** An event the server still raises at its own instant was not late, whatever its step's number says. */
		if (bInTimeInAppliedStep)
		{
			Arrived->EventArrivalSlack.NoteEventInAppliedStep(ServerFrame);
		}
		else
		{
			Arrived->EventArrivalSlack.NoteEvent(ServerFrame, Arrived->LastAppliedFrame);
		}
	};
	/** What the other clients get of an event raised late: the event as accepted, stamped just inside the state this server frame leaves, which is where its handlers ran; never before its own stamp, and a later client frame of the owner after the one before it. */
	auto MakeLateForward = [this, &Owner, &Accepted, StampedFrame, StampedFraction]()
	{
		FVerseReplicatedInputEntry Forwarded = Accepted;
		if (SubStepDrainedStep == INDEX_NONE)
		{
			return Forwarded;
		}
		/** Instants in 256ths of a step, the stamp's own grid. */
		const int64 Drained = SubStepDrainedStep * 256 + FMath::FloorToInt64(SubStepDrainedFraction * 256.0);
		const int64 Own = static_cast<int64>(Accepted.ServerFrame) * 256 + static_cast<int64>(Accepted.ServerFrameFraction);
		const bool bSameClientFrame = Owner.bHasLateForward && Owner.LateForwardStampedFrame == StampedFrame && Owner.LateForwardStampedFraction == StampedFraction;
		int64 Instant = FMath::Max(Own, Drained - 16);
		if (Owner.bHasLateForward)
		{
			Instant = bSameClientFrame ? Owner.LateForwardInstant : FMath::Max(Instant, Owner.LateForwardInstant + 1);
		}
		Instant = FMath::Max(FMath::Min(Instant, Drained - 1), Own);
		Owner.bHasLateForward = true;
		Owner.LateForwardStampedFrame = StampedFrame;
		Owner.LateForwardStampedFraction = StampedFraction;
		Owner.LateForwardInstant = Instant;
		Forwarded.ServerFrame = static_cast<int32>(Instant / 256);
		Forwarded.ServerFrameFraction = static_cast<uint8>(Instant % 256);
		return Forwarded;
	};
	/** A frame the server already ran, in the ring or past it, is raised at once with no step of its own left to sum into: the amounts raised in one server step share one step's bound. */
	const FSourceBuffer* SourceBuffer = SourceBuffers.Find(SourcePlayerId);
	/** The ring holds a lead of steps ahead of the server's step and the rest of its capacity behind it, the boundary excluded so the oldest late frame and the furthest lead never share a slot; an older frame is raised whole instead. */
	const uint64 LateDepth = static_cast<uint64>(FMath::Max<int64>(1, static_cast<int64>(RemoteRingCapacity()) - GetMaxInputFrameLead()));
	const bool bOverAge = CurrentStep >= ServerFrame + LateDepth;
	/** A player's first input has no applied frame of its own: the server's last applied frame stands in, or an input stamped for a step already run would be stored where no step reads it. */
	const bool bSourceApplied = SourceBuffer != nullptr && SourceBuffer->LastAppliedFrame != TNumericLimits<uint64>::Max();
	const uint64 LastAppliedFrame = bSourceApplied ? SourceBuffer->LastAppliedFrame : ((GCadenceInputApplyLateInput != 0) ? LastServerAppliedFrame : TNumericLimits<uint64>::Max());
	const bool bStepApplied = LastAppliedFrame != TNumericLimits<uint64>::Max() && ServerFrame <= LastAppliedFrame;
	/** A step is applied before the frame that only starts it: an instant past what that frame drained to is still ahead, and is raised there rather than now. */
	const bool bInstantAhead = SubStepDrainedStep != INDEX_NONE && !CadenceSubStepIsDue(static_cast<int64>(ServerFrame), Fraction, SubStepDrainedStep, SubStepDrainedFraction);
	/** A cumulative entry with every part it can hold folds a further client frame's amount into its last one, which no longer bounds a part queued for that frame. */
	const FCadenceInputEntry* Existing = ReadEntry(SourcePlayerId, ServerFrame, &InputAction);
	const bool bSameClientFrame = Owner.bHasFrame && Owner.FrameNumber == ServerFrame && Owner.FrameFraction == Accepted.ServerFrameFraction;
	const bool bEntryFull = bCumulative && Existing != nullptr && Existing->SubStepParts.Num() >= UE::Cadence::MaxSubStepPartsPerEntry && !(bSameClientFrame && Owner.bFrameHeld);
	/** An action the cap leaves without a ring has no step entry to be raised from, whichever step it is stamped for. */
	const bool bNoRing = SourceBuffer != nullptr && SourceBuffer->IsRefusedByActionCap(&InputAction);
	/** Such a frame, and an action without a ring, is raised at once under the late bound. */
	const bool bHeld = !bOverAge && bStepApplied && bInstantAhead && !bEntryFull && !bNoRing;
	const bool bLate = bOverAge || bNoRing || (bStepApplied && !bHeld);
	TOptional<FVector> LateUsedBefore;
	if (bCumulative && bLate)
	{
		if (Owner.LateRaiseStep != CurrentStep)
		{
			Owner.LateRaiseStep = CurrentStep;
			Owner.LateRaiseUsed = FVector::ZeroVector;
		}
		LateUsedBefore = Owner.LateRaiseUsed;
		FVector Used = Owner.LateRaiseUsed;
		Accepted.InputValue = TakeCumulativeBudget(Used, Accepted.InputValue, CumulativeBound);
	}
	/** The step's bound is spent by what the validation lets through, so a rejected event leaves it to the next. */
	auto SpendLateBudget = [&Owner, &LateUsedBefore, &Accepted]()
	{
		if (LateUsedBefore.IsSet())
		{
			Owner.LateRaiseUsed = LateUsedBefore.GetValue() + Accepted.InputValue.GetAbs();
		}
	};
	if (bOverAge)
	{
		/** Past the ring: raised whole, and the owner hears of a change or a rejection as for a frame in the ring. */
		FCadenceInputEntry LateEvent = MakeEvent();
		if (!ValidateServerInput(SourcePlayerId, &InputAction, ServerFrame, LateEvent) || LateEvent.TriggerEventMask == ETriggerEvent::None)
		{
			Raiser.Server_PatchOwnerInput(&InputAction, MakeRejectedVerseEntry(Accepted));
			return true;
		}
		NoteArrival(/*bInTimeInAppliedStep*/ false);
		Accepted.InputValue = LateEvent.Value.Get<FVector>();
		Accepted.TriggerEvent = LateEvent.TriggerEventMask;
		SpendLateBudget();
#if !UE_BUILD_SHIPPING
		if (GCadenceDebugCheckOwnerRaises != 0)
		{
			NoteOwnerInputAccepted(SourcePlayerId, InputAction, ServerFrame, Accepted.InputValue, Accepted.TriggerEvent, Accepted.ElapsedTime);
		}
#endif
		if (Changed())
		{
			Raiser.Server_PatchOwnerInput(&InputAction, Accepted);
		}
		/** The server runs its handlers, so the other clients hear of it, where it ran. */
		Raiser.Server_ForwardOwnerInput(&InputAction, MakeLateForward());
		FCadenceOwnerInputRaise WholeRaise;
		WholeRaise.StepFraction = Fraction;
		WholeRaise.ServerFrame = static_cast<int32>(ServerFrame);
		NoteWholeRaiseLevel(Source, InputAction, ServerFrame, Fraction, LateEvent);
		RaiseOwnerInput(Raiser, &InputAction, Accepted.InputValue, Accepted.TriggerEvent, Accepted.ElapsedTime, WholeRaise);
		return true;
	}

	/** A cumulative action's bound is a step's: this event gets what the step's earlier client frames left of it, so the sum the server applies, the events the other clients get and the owner's record agree. */
	if (bCumulative && Existing != nullptr)
	{
		const TConstArrayView<FCadenceInputEntry::FSubStepPart> Parts = bSameClientFrame ? TConstArrayView<FCadenceInputEntry::FSubStepPart>(Owner.PartsBeforeFrame) : TConstArrayView<FCadenceInputEntry::FSubStepPart>(Existing->SubStepParts);
		FVector Used = FVector::ZeroVector;
		bool bLeftWirePartOut = false;
		for (const FCadenceInputEntry::FSubStepPart& Part : Parts)
		{
			/** The first part with no events at this frame's instant is the one the wire brought for this client frame, whose place the frame's own part takes (CadenceSubStepFindWirePart): not a second amount. */
			const bool bWirePartOfThisFrame = !bLeftWirePartOut && Part.Events == ETriggerEvent::None && Part.Fraction == Fraction;
			bLeftWirePartOut |= bWirePartOfThisFrame;
			Used += bWirePartOfThisFrame ? FVector::ZeroVector : Part.Value.GetAbs();
		}
		Accepted.InputValue = TakeCumulativeBudget(Used, Accepted.InputValue, CumulativeBound);
	}

	/** The project's validation judges the event before it joins the step. */
	FCadenceInputEntry Event = MakeEvent();
	if (!ValidateServerInput(SourcePlayerId, &InputAction, ServerFrame, Event) || Event.TriggerEventMask == ETriggerEvent::None)
	{
		Raiser.Server_PatchOwnerInput(&InputAction, MakeRejectedVerseEntry(Accepted));
		return true;
	}
	NoteArrival(bHeld);

	/** The observers and the owner get this event as the server applies it, with the value and the event the bounds and the validation left, not the ones the owner sent. */
	Accepted.InputValue = Event.Value.Get<FVector>();
	Accepted.TriggerEvent = Event.TriggerEventMask;
	SpendLateBudget();
#if !UE_BUILD_SHIPPING
	if (GCadenceDebugCheckOwnerRaises != 0)
	{
		NoteOwnerInputAccepted(SourcePlayerId, InputAction, ServerFrame, Accepted.InputValue, Accepted.TriggerEvent, Accepted.ElapsedTime);
	}
#endif
	const bool bChanged = Changed();
	const bool bStepWasActive = Existing != nullptr && IsEntryActive(*Existing);
	FCadenceInputEntry Merged = MergeSubStepClientFrame(Owner, Existing, Event, ServerFrame, Accepted.ServerFrameFraction, Fraction, bCumulative);
	Owner.bFrameHeld = bHeld;
	Owner.StampedFrameNumber = StampedFrame;
	Owner.StampedFrameFraction = StampedFraction;

	/** A frame the server already ran is raised below, as the component raises a late arrival; its level still holds forward from the ring. */
	IngestEntry(SourcePlayerId, ServerFrame, &InputAction, Merged);
	/** The owner's stream is seen through this frame; the heartbeat tells the other clients, whose proxies hold a level as known through it. */
	FSourceBuffer& Accepting = SourceBuffers.FindOrAdd(SourcePlayerId);
	Accepting.NewestAcceptedOwnerFrame = (Accepting.NewestAcceptedOwnerFrame == TNumericLimits<uint64>::Max()) ? ServerFrame : FMath::Max(Accepting.NewestAcceptedOwnerFrame, ServerFrame);
	/** The other clients get the entry now, as the server accepted it, with its frame and fraction: before this server applies it, not after. One raised late goes with the instant it is raised at. */
	Raiser.Server_ForwardOwnerInput(&InputAction, bLate ? MakeLateForward() : Accepted);
	if (bChanged)
	{
		Raiser.Server_PatchOwnerInput(&InputAction, Accepted);
	}
	if (bHeld)
	{
		/** As a step's entry records its parts: a cumulative frame with an amount or an edge, a level frame with an edge or a change of level. */
		const bool bEdge = EnumHasAnyFlags(Owner.Frame.TriggerEventMask, EdgeEvents);
		const bool bLevelChanged = !Owner.bHasPrevFrame || Owner.PrevFrame.Value.Get<FVector>() != Owner.Frame.Value.Get<FVector>() || (Owner.PrevFrame.TriggerEventMask & LevelEvents) != (Owner.Frame.TriggerEventMask & LevelEvents);
		/** A level the server let lapse (cadence.Input.MaxHeldForwardFrames) is not in the step it applied: the owner's first frame for that step brings it back, though it changes nothing for the owner. */
		const FCadenceInputEntry* AppliedAtStep = FindAppliedEntry(SourcePlayerId, ServerFrame, &InputAction);
		const bool bResumesLevel = !bStepWasActive && IsEntryActive(Owner.Frame) && (AppliedAtStep == nullptr || !IsEntryActive(*AppliedAtStep));
		if (bEdge || (bCumulative ? Owner.Frame.Value.IsNonZero() : (bLevelChanged || bResumesLevel)))
		{
			QueueHeldOwnerFrame(Source, InputAction, ServerFrame, Fraction, Owner.Frame, EnumHasAnyFlags(Event.TriggerEventMask, EndEvents));
		}
	}
	else if (bLate)
	{
		FCadenceOwnerInputRaise WholeRaise;
		WholeRaise.StepFraction = Fraction;
		WholeRaise.ServerFrame = static_cast<int32>(ServerFrame);
		NoteWholeRaiseLevel(Source, InputAction, ServerFrame, Fraction, Event);
		RaiseOwnerInput(Raiser, &InputAction, Accepted.InputValue, Accepted.TriggerEvent, Accepted.ElapsedTime, WholeRaise);
	}
	return true;
}

FCadenceInputEntry UCadenceInputSubsystem::MergeSubStepClientFrame(FSubStepFrames& Frames, const FCadenceInputEntry* Existing, const FCadenceInputEntry& Event, uint64 ServerFrame, uint8 FrameFraction, float Fraction, bool bCumulative) const
{
	/** The events of one client frame (one stamp) are one frame entry; the frame before it is what a level change is measured against. */
	const bool bSameClientFrame = Frames.bHasFrame && Frames.FrameNumber == ServerFrame && Frames.FrameFraction == FrameFraction;
	if (bSameClientFrame)
	{
		/** The events of one client frame carry the frame's one amount: a later event adds its edge, not the amount again. */
		if (bCumulative)
		{
			Frames.Frame.TriggerEventMask |= Event.TriggerEventMask;
		}
		else
		{
			CadenceMergeInputEntry(Frames.Frame, Event, false);
		}
	}
	else
	{
		if (Frames.bHasFrame)
		{
			Frames.PrevFrame = Frames.Frame;
			Frames.bHasPrevFrame = true;
		}
		Frames.Frame = Event;
		Frames.bHasFrame = true;
		Frames.FrameNumber = ServerFrame;
		Frames.FrameFraction = FrameFraction;
	}
	const FCadenceInputEntry* Previous = Frames.bHasPrevFrame ? &Frames.PrevFrame : nullptr;

	/** The step's entry: the parts before this client frame, then the frame's events and the part they record, redone when the frame grows. */
	FCadenceInputEntry Merged;
	if (Existing != nullptr)
	{
		Merged = *Existing;
		if (bSameClientFrame)
		{
			Merged.SubStepParts = Frames.PartsBeforeFrame;
		}
		else
		{
			Frames.PartsBeforeFrame = Merged.SubStepParts;
		}
		if (bSameClientFrame && bCumulative)
		{
			Merged.TriggerEventMask |= Event.TriggerEventMask;
		}
		else
		{
			CadenceMergeInputEntry(Merged, Event, bCumulative);
		}
	}
	else
	{
		Merged = Event;
		Merged.SubStepFraction = 0.0f;
		Merged.SubStepParts.Reset();
		Frames.PartsBeforeFrame.Reset();
	}
	CadenceSubStepAddFrame(Merged, Previous, Frames.Frame, Fraction, bCumulative);
	if (!bCumulative)
	{
		CadenceSubStepAddLevelPart(Merged, Previous, Frames.Frame, Fraction);
	}
	return Merged;
}

void UCadenceInputSubsystem::NoteWholeRaiseLevel(const APlayerState& Source, const UInputAction& InputAction, uint64 ServerFrame, float Fraction, const FCadenceInputEntry& Event)
{
	/** Only an action FireWeightedSubStepInput weighs keeps a level. */
	if (!CadenceIsSubStepWeightLevelsEnabled() || InputAction.ValueType == EInputActionValueType::Boolean || IsCumulativeAction(&InputAction) || CadenceIsPerPartAction(&InputAction))
	{
		return;
	}
	LLM_SCOPE_BYTAG(Cadence_Input);
	const FSubStepLevelKey Key{ Source.GetPlayerId(), &InputAction };
	FSubStepLevel* State = &SubStepLevels.FindOrAdd(Key);
	/** What the frame's mean left to raise after the step, the level it ended on or the edge that ended it, is raised before this event rather than dropped or raised after it. */
	if (State->bFrameEndPending)
	{
		State->bFrameEndPending = false;
		const FPendingSubStepInput FrameEnd = State->FrameEnd;
		FireSubStepPart(FrameEnd, GCadenceDebugLogServerInput != 0);
		/** A handler of that raise can have changed the map. */
		State = &SubStepLevels.FindOrAdd(Key);
	}
	/** The events of one client frame are raised one by one and are one level: a press keeps its Started for the tap it may end as. */
	if (State->bHasLast && State->Last.Frame == ServerFrame && State->Last.Fraction == Fraction)
	{
		CadenceMergeInputEntry(State->Last.Entry, Event, /*bCumulative*/ false);
	}
	else
	{
		State->Last = FPendingSubStepInput();
		State->Last.Player = &Source;
		State->Last.SourcePlayerId = Source.GetPlayerId();
		State->Last.Frame = ServerFrame;
		State->Last.Fraction = Fraction;
		State->Last.Action = &InputAction;
		State->Last.Entry = Event;
		State->Last.Entry.SubStepParts.Reset();
	}
	State->Last.bEndedLast = EnumHasAnyFlags(Event.TriggerEventMask, EndEvents);
	State->bHasLast = true;
}

void UCadenceInputSubsystem::QueueHeldOwnerFrame(const APlayerState& Source, const UInputAction& InputAction, uint64 ServerFrame, float Fraction, const FCadenceInputEntry& Frame, bool bEndedLast)
{
	LLM_SCOPE_BYTAG(Cadence_Input);
	const int32 SourcePlayerId = Source.GetPlayerId();
	/** One part per client frame, as a step's entry keeps them: an earlier event of the frame queued the part, or the step carried a level to this instant, and the frame's events so far replace either. */
	FPendingSubStepInput* Part = PendingSubStepInput.FindByPredicate([SourcePlayerId, &InputAction, ServerFrame, Fraction](const FPendingSubStepInput& Queued)
	{
		return Queued.SourcePlayerId == SourcePlayerId && Queued.Frame == ServerFrame && Queued.Fraction == Fraction && Queued.Action.Get() == &InputAction;
	});
	if (Part == nullptr)
	{
		/** Parts fire in queue order: the frame goes ahead of its action's first part stamped after it, however the two arrived. */
		const int32 LaterIndex = PendingSubStepInput.IndexOfByPredicate([SourcePlayerId, &InputAction, ServerFrame, Fraction](const FPendingSubStepInput& Queued)
		{
			return Queued.SourcePlayerId == SourcePlayerId && Queued.Action.Get() == &InputAction && CadenceSubStepIsDue(static_cast<int64>(ServerFrame), Fraction, static_cast<int64>(Queued.Frame), static_cast<double>(Queued.Fraction));
		});
		Part = (LaterIndex != INDEX_NONE) ? &PendingSubStepInput.InsertDefaulted_GetRef(LaterIndex) : &PendingSubStepInput.AddDefaulted_GetRef();
		Part->Player = &Source;
		Part->SourcePlayerId = SourcePlayerId;
		Part->Frame = ServerFrame;
		Part->Fraction = Fraction;
		Part->Action = &InputAction;
	}
	Part->OwnerRaiseKind = ECadenceOwnerInputRaiseKind::Part;
	/** A press that replaces the part of a release it shares a client frame with: the end is still raised with its own activation's time. */
	if (!bEndedLast && Part->bEndedLast.Get(false))
	{
		Part->EndedElapsedTime = Part->Entry.ElapsedProcessedTime;
	}
	Part->bEndedLast = bEndedLast;
	Part->Entry = Frame;
	Part->Entry.SubStepParts.Reset();
	/** As QueueSubStepInput queues a cumulative part: an amount of its own fires Triggered even where its events had none. */
	if (IsCumulativeAction(&InputAction) && Frame.Value.IsNonZero())
	{
		Part->Entry.TriggerEventMask |= ETriggerEvent::Triggered;
	}
}

bool UCadenceInputSubsystem::FireOwnerRaiser(const FPendingSubStepInput& Part, bool bLog)
{
	const UInputAction* Action = Part.Action.Get();
	const FOwnerRaiser* Owner = Action ? OwnerRaisers.Find(FSubStepLevelKey{ Part.SourcePlayerId, Action }) : nullptr;
	UCadenceInputReplicationComponent* Component = Owner ? Owner->Component.Get() : nullptr;
	if (Component == nullptr)
	{
		return false;
	}
	const FVector Value = Part.Entry.Value.Get<FVector>();
	const bool bRelease = Value.IsNearlyZero() && EnumHasAnyFlags(Part.Entry.TriggerEventMask, ETriggerEvent::Completed | ETriggerEvent::Canceled);
	/** A release and a new press in one part: the end is the earlier activation's, raised first with no value, and the press after it stands. */
	const bool bEndsThenGoesOn = Part.bEndedLast.IsSet() && !Part.bEndedLast.GetValue() && EnumHasAnyFlags(Part.Entry.TriggerEventMask, EndEvents) && EnumHasAnyFlags(Part.Entry.TriggerEventMask, ETriggerEvent::Started);
	if (bEndsThenGoesOn)
	{
		for (const ETriggerEvent Event : FiringOrder)
		{
			if (EnumHasAnyFlags(Part.Entry.TriggerEventMask & EndEvents, Event))
			{
				FCadenceOwnerInputRaise Raise;
				Raise.StepFraction = Part.Fraction;
				Raise.Kind = Part.OwnerRaiseKind;
				Raise.ServerFrame = static_cast<int32>(Part.Frame);
				RaiseOwnerInput(*Component, Action, FVector::ZeroVector, Event, Part.EndedElapsedTime.Get(Part.Entry.ElapsedProcessedTime), Raise);
			}
		}
	}
	for (const ETriggerEvent Event : FiringOrder)
	{
		/** A release holds no level: its zero value raised as Ongoing or Triggered would read as a held input at rest. */
		if (!EnumHasAnyFlags(Part.Entry.TriggerEventMask, Event) || (bRelease && EnumHasAnyFlags(LevelEvents, Event)) || (bEndsThenGoesOn && EnumHasAnyFlags(EndEvents, Event)))
		{
			continue;
		}
		if (bLog)
		{
			UE_CADENCE_LOG(Log, "[server] sub-step raise %ls pid=%d trigger=%ls value=%ls sf=%llu+%.3f",
				*GetNameSafe(Action), Part.SourcePlayerId, *UE::Input::LexToString(Event), *Value.ToString(), (unsigned long long)Part.Frame, Part.Fraction);
		}
		FCadenceOwnerInputRaise Raise;
		Raise.StepFraction = Part.Fraction;
		Raise.Kind = Part.OwnerRaiseKind;
		Raise.ServerFrame = static_cast<int32>(Part.Frame);
		RaiseOwnerInput(*Component, Action, Value, Event, Part.Entry.ElapsedProcessedTime, Raise);
	}
	return true;
}

void UCadenceInputSubsystem::RaiseOwnerInput(UCadenceInputReplicationComponent& Raiser, const UInputAction* InputAction, const FVector& InputValue, const ETriggerEvent TriggerEvent, const float ElapsedTime, FCadenceOwnerInputRaise Raise)
{
#if !UE_BUILD_SHIPPING
	if (GCadenceDebugCheckOwnerRaises != 0)
	{
		NoteOwnerInputRaised(Raiser, InputAction, InputValue, TriggerEvent, ElapsedTime, Raise);
	}
#endif
	/** Restored after, not cleared: a listener of this raise can make another, which nests. */
	Raise.Raiser = &Raiser;
	TGuardValue<TOptional<FCadenceOwnerInputRaise>> InProgressGuard(OwnerInputRaiseInProgress, Raise);
	Raiser.RaiseScheduledInput(InputAction, InputValue, TriggerEvent, ElapsedTime, Raise.ServerFrame);
}

#if !UE_BUILD_SHIPPING
void UCadenceInputSubsystem::NoteOwnerInputAccepted(int32 SourcePlayerId, const UInputAction& InputAction, uint64 ServerFrame, const FVector& Value, ETriggerEvent TriggerEvent, float ElapsedTime)
{
	FOwnerRaiseCheck& Check = OwnerRaiseChecks.FindOrAdd(FSubStepLevelKey{ SourcePlayerId, &InputAction });
	FOwnerRaiseCheckStep& Step = Check.Steps.FindOrAdd(ServerFrame);
	Step.AcceptedStarts += EnumHasAnyFlags(TriggerEvent, ETriggerEvent::Started) ? 1 : 0;
	if (EnumHasAnyFlags(TriggerEvent, EndEvents))
	{
		Step.AcceptedEndTimes.Add(ElapsedTime);
	}
	/** Every event of a client frame carries its amount: it counts once, on the Triggered event as on the raise side. */
	if (IsCumulativeAction(&InputAction))
	{
		if (EnumHasAnyFlags(TriggerEvent, ETriggerEvent::Triggered))
		{
			Step.AcceptedAmount += Value;
			Step.bAcceptedTriggered = true;
		}
		else if (EnumHasAnyFlags(TriggerEvent, ETriggerEvent::Started))
		{
			Step.AcceptedStartedAmount += Value;
		}
	}
	else if (EnumHasAnyFlags(TriggerEvent, ETriggerEvent::Started | LevelEvents))
	{
		Step.AcceptedValues.AddUnique(Value);
		Check.RecentAcceptedValues.Remove(Value);
		if (Check.RecentAcceptedValues.Num() >= 16)
		{
			Check.RecentAcceptedValues.RemoveAt(0);
		}
		Check.RecentAcceptedValues.Add(Value);
	}
}

void UCadenceInputSubsystem::NoteOwnerInputRaised(const UCadenceInputReplicationComponent& Raiser, const UInputAction* InputAction, const FVector& Value, ETriggerEvent TriggerEvent, float ElapsedTime, const FCadenceOwnerInputRaise& Raise)
{
	const APlayerState* Source = Cast<APlayerState>(Raiser.GetOwner());
	if (const APlayerController* Controller = Source ? nullptr : Cast<APlayerController>(Raiser.GetOwner()))
	{
		Source = Controller->PlayerState;
	}
	if (Source == nullptr || InputAction == nullptr || Raise.ServerFrame < 0)
	{
		return;
	}
	FOwnerRaiseCheckStep& Step = OwnerRaiseChecks.FindOrAdd(FSubStepLevelKey{ Source->GetPlayerId(), InputAction }).Steps.FindOrAdd(static_cast<uint64>(Raise.ServerFrame));
	Step.RaisedStarts += TriggerEvent == ETriggerEvent::Started ? 1 : 0;
	if (TriggerEvent == ETriggerEvent::Completed || TriggerEvent == ETriggerEvent::Canceled)
	{
		Step.RaisedEndTimes.Add(ElapsedTime);
		return;
	}
	/** A weighted mean or a frame-end level is a value the server makes on purpose (cadence.VariableFrame.SubStepWeightLevels). */
	const bool bOwnersValue = Raise.Kind == ECadenceOwnerInputRaiseKind::Whole || Raise.Kind == ECadenceOwnerInputRaiseKind::Part;
	if (IsCumulativeAction(InputAction))
	{
		Step.RaisedAmount += TriggerEvent == ETriggerEvent::Triggered ? Value : FVector::ZeroVector;
	}
	else if (bOwnersValue)
	{
		Step.RaisedValues.AddUnique(Value);
	}
}

void UCadenceInputSubsystem::CheckOwnerRaises(int32 SourcePlayerId, uint64 AppliedFrame)
{
	/** Late input of a step is raised once it arrives; a few steps past its apply it has. */
	constexpr uint64 SettleSteps = 4;
	enum class EMismatch : uint8 { Presses, Value, HoldTime, Amount };
	for (auto CheckIt = OwnerRaiseChecks.CreateIterator(); CheckIt; ++CheckIt)
	{
		TPair<FSubStepLevelKey, FOwnerRaiseCheck>& Pair = *CheckIt;
		if (Pair.Key.PlayerId != SourcePlayerId)
		{
			continue;
		}
		const UInputAction* Action = Pair.Key.Action.ResolveObjectPtr();
		for (auto It = Pair.Value.Steps.CreateIterator(); It; ++It)
		{
			const uint64 StepFrame = It.Key();
			if (StepFrame + SettleSteps > AppliedFrame)
			{
				continue;
			}
			const FOwnerRaiseCheckStep& Step = It.Value();
			auto Report = [this, &Pair, Action, SourcePlayerId, StepFrame](EMismatch Kind, const FString& What)
			{
				bool bAlreadyWarned = false;
				WarnedOwnerRaiseMismatches.Add(TPair<FSubStepLevelKey, uint8>(Pair.Key, static_cast<uint8>(Kind)), &bAlreadyWarned);
				if (bAlreadyWarned)
				{
					UE_CADENCE_LOG(Verbose, "[server] cadence.Debug.CheckOwnerRaises: %ls of player %d at server step %llu: %ls", *GetNameSafe(Action), SourcePlayerId, (unsigned long long)StepFrame, *What);
				}
				else
				{
					UE_CADENCE_LOG(Warning, "[server] cadence.Debug.CheckOwnerRaises: %ls of player %d at server step %llu: %ls (later ones of this kind log at Verbose)", *GetNameSafe(Action), SourcePlayerId, (unsigned long long)StepFrame, *What);
				}
			};
			if (Step.RaisedStarts != Step.AcceptedStarts)
			{
				Report(EMismatch::Presses, FString::Printf(TEXT("the server raised %d presses, the owner sent %d"), Step.RaisedStarts, Step.AcceptedStarts));
			}
			/** A step without the owner's events holds a level forward, which the server may decay; only a step the owner sent is judged on its values. */
			const bool bOwnerSentStep = Step.AcceptedStarts > 0 || !Step.AcceptedValues.IsEmpty() || !Step.AcceptedEndTimes.IsEmpty();
			for (const FVector& Raised : Step.RaisedValues)
			{
				if (bOwnerSentStep && !Step.AcceptedValues.Contains(Raised) && !Pair.Value.RecentAcceptedValues.Contains(Raised))
				{
					Report(EMismatch::Value, FString::Printf(TEXT("the server raised a value the owner never sent, (%.9g, %.9g, %.9g)"), Raised.X, Raised.Y, Raised.Z));
					break;
				}
			}
			for (const float Raised : Step.RaisedEndTimes)
			{
				if (!Step.AcceptedEndTimes.Contains(Raised))
				{
					Report(EMismatch::HoldTime, FString::Printf(TEXT("the server raised a release hold time the owner never sent, %.9g s"), Raised));
					break;
				}
			}
			const FVector AcceptedAmount = Step.bAcceptedTriggered ? Step.AcceptedAmount : Step.AcceptedStartedAmount;
			if (!Step.RaisedAmount.Equals(AcceptedAmount, UE_KINDA_SMALL_NUMBER))
			{
				Report(EMismatch::Amount, FString::Printf(TEXT("the server raised an amount of (%.9g, %.9g, %.9g), the owner sent (%.9g, %.9g, %.9g)"), Step.RaisedAmount.X, Step.RaisedAmount.Y, Step.RaisedAmount.Z, AcceptedAmount.X, AcceptedAmount.Y, AcceptedAmount.Z));
			}
			It.RemoveCurrent();
		}
		if (Pair.Value.Steps.IsEmpty() && Action == nullptr)
		{
			CheckIt.RemoveCurrent();
		}
	}
}
#endif

void UCadenceInputSubsystem::OnClientReceivedInput(int32 SourcePlayerId, uint64 ServerFrame, const UInputAction* Action, const FCadenceInputEntry& Entry)
{
	check(IsInGameThread());
	UE::Cadence::FCadencePerfScope IngestScope(PerfCounters, UE::Cadence::EPerfPhase::InputIngest);
	if (Action == nullptr || !UE::Cadence::IsAssignedPlayerId(SourcePlayerId) || GetWorld() == nullptr)
	{
		return;
	}

	/** Every local player, not the first: split-screen player 2's echo must not land as remote input in its local-frame ring. */
	if (APlayerController* LocalPC = FindLocalController(SourcePlayerId))
	{
		ReconcileOwnerEcho(LocalPC, SourcePlayerId, ServerFrame, Action, Entry);
		return;
	}

	/** Other player: land at SERVER frame (not converted to local); offset changes between send and echo. Conversion on READ in ToRingFrame. */
	const FCadenceInputEntry* Existing = ReadEntry(SourcePlayerId, ServerFrame, Action);
	const ETriggerEvent AlreadyArrived = Existing ? Existing->TriggerEventMask : ETriggerEvent::None;
	const FCadenceInputEntry* Predicted = FindAppliedEntry(SourcePlayerId, ServerFrame, Action);
	const ETriggerEvent Fired = Predicted ? Predicted->TriggerEventMask : ETriggerEvent::None;
	/** Forwarded on accept, the entries of one step arrive one by one, so a late one is judged against the ring rather than a recorded prediction. */
	CheckRemoteInputMispredict(SourcePlayerId, ServerFrame, Action, Entry, /*bResolveUnpredicted*/ ForwardsOnAccept());
	IngestEntry(SourcePlayerId, ServerFrame, Action, Entry);

	/** An end edge the forward pass passed without firing reaches the consumers once from the next forward frame; a re-sent copy of the frame carries nothing new. */
	const uint64 CurrentFrame = ToRingFrame(SourcePlayerId, UCadenceSubsystem::GetCadenceFrameNumber(GetWorld()));
	if (ServerFrame <= CurrentFrame && !IsSwallowedEnd(SourcePlayerId, ServerFrame, Entry.TriggerEventMask, Action))
	{
		CarryLateEndEdges(SourcePlayerId, ServerFrame, Action, Entry.TriggerEventMask & ~(AlreadyArrived | Fired), Entry);
	}
}

void UCadenceInputSubsystem::PatchOwnerInput(const APlayerState& Source, const UInputAction& InputAction, const FVerseReplicatedInputEntry& Input)
{
	check(IsInGameThread());
	UE::Cadence::FCadencePerfScope IngestScope(PerfCounters, UE::Cadence::EPerfPhase::InputIngest);
	APlayerController* LocalPC = IsInputSourcePlayer(&Source) ? FindLocalController(Source.GetPlayerId()) : nullptr;
	if (LocalPC == nullptr || Input.ServerFrame < 0)
	{
		return;
	}

	/** The one event as the frame entry the record is patched from; a release the server made up is a rejection, the record is cancelled rather than re-valued. */
	FCadenceInputEntry Entry = MakeIdleEntry(&InputAction);
	Entry.Value = FInputActionValue(InputAction.ValueType, Input.InputValue);
	Entry.TriggerEventMask = Input.TriggerEvent;
	Entry.ElapsedProcessedTime = Input.ElapsedTime;
	Entry.ElapsedTriggeredTime = Input.ElapsedTime;
	const bool bRejected = EnumHasAnyFlags(static_cast<EVerseForwardedInputFlags>(Input.ForwardFlags), EVerseForwardedInputFlags::SilentRelease);
	PatchVerseOwnerInput(LocalPC, Source.GetPlayerId(), static_cast<uint64>(Input.ServerFrame), &InputAction, Entry, bRejected);
}

void UCadenceInputSubsystem::PatchVerseOwnerInput(APlayerController* LocalPC, int32 SourcePlayerId, uint64 ServerFrame, const UInputAction* Action, const FCadenceInputEntry& Entry, bool bRejected)
{
	if (!PatchLocalVerseInputHook.IsBound())
	{
		return;
	}
	const bool bLog = GCadenceDebugLogReconcile != 0;

	/** The stamp names the frame the owner acted in only through the mapping; the recorder finds the record near it. */
	uint64 LocalFrame = 0;
	if (!MapServerToLocalFrame(ServerFrame, LocalFrame))
	{
		UE_CLOGF(bLog, LogCadence, Log, "[reconcile] patch %ls sf=%llu skipped: no local frame maps to it yet", *GetNameSafe(Action), (unsigned long long)ServerFrame);
		return;
	}
	uint64 PatchedFrame = LocalFrame;
	if (!PatchLocalVerseInputHook.Execute(*LocalPC, LocalFrame, Action, Entry, bRejected, PatchedFrame))
	{
		return;
	}

	int32 NumQueued = 0;
	UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(GetWorld());
	if (StateCache != nullptr && LocalPC->PlayerState != nullptr)
	{
		/** Slot F is the state frame F starts from, before its input was applied, so the replay of F re-raises the patched input. */
		NumQueued = StateCache->QueueResimForDriver(LocalPC->PlayerState, PatchedFrame);
	}
	UE_CLOGF(bLog, LogCadence, Log, "[reconcile] patch %ls sf=%llu lf=%llu server=(%ls|%ls) -> %d object(s) queued",
		*GetNameSafe(Action), (unsigned long long)ServerFrame, (unsigned long long)PatchedFrame, *Entry.Value.ToString(), *UE::Input::LexToString(Entry.TriggerEventMask), NumQueued);
}

void UCadenceInputSubsystem::OnClientReceivedHeartbeat(int32 SourcePlayerId, uint64 NewestProcessedServerFrame, uint64 NewestAcceptedOwnerFrame)
{
	check(IsInGameThread());
	UE::Cadence::FCadencePerfScope IngestScope(PerfCounters, UE::Cadence::EPerfPhase::InputIngest);
	if (!UE::Cadence::IsAssignedPlayerId(SourcePlayerId) || IsLocalSourcePlayerId(SourcePlayerId))
	{
		return;
	}

	LLM_SCOPE_BYTAG(Cadence_Input);
	/** Always the latest, so a restarted server timeline does not leave a stale frame behind. */
	FSourceBuffer& SourceBuffer = SourceBuffers.FindOrAdd(SourcePlayerId);
	SourceBuffer.NewestProcessedServerFrame = NewestProcessedServerFrame;
	if (NewestAcceptedOwnerFrame > 0)
	{
		SourceBuffer.NewestAcceptedOwnerFrame = NewestAcceptedOwnerFrame;
	}
	const uint64 Reported = (SourceBuffer.NewestAcceptedOwnerFrame != TNumericLimits<uint64>::Max()) ? FMath::Max(NewestProcessedServerFrame, SourceBuffer.NewestAcceptedOwnerFrame) : NewestProcessedServerFrame;
	/** A forward sends only changes, so a frame without an entry holds the previous level; the heartbeat only dates how long the level is known held. */
	DateKnownInstant(SourceBuffer, static_cast<double>(Reported));
}

void UCadenceInputSubsystem::ReconcileOwnerEcho(APlayerController* LocalPC, int32 SourcePlayerId, uint64 ServerFrame, const UInputAction* Action, const FCadenceInputEntry& Entry)
{
	UWorld* World = GetWorld();
	const bool bLog = GCadenceDebugLogReconcile != 0;

	/** An action Cadence does not send for this player (Verse input rides its own RPC) has no prediction here to reconcile; its echo is for the observers. */
	if (!SendsActionFor(LocalPC, Action))
	{
		return;
	}

	/** Refuse until the frame maps; treating an unset offset as 0 would corrupt the ring. */
	uint64 GuessLocalFrame = 0;
	if (!MapServerToLocalFrame(ServerFrame, GuessLocalFrame))
	{
		if (bLog)
		{
			UE_CADENCE_LOG(Log, "[reconcile] %ls sf=%llu skipped: no local frame maps to it yet", *GetNameSafe(Action), ServerFrame);
		}
		return;
	}

	/** The stamp each frame was first sent with decides which local frame an echo belongs to; the mapping is only the first guess, and is wrong after a snap. */
	const TOptional<uint64> StampedLocalFrame = FindLocalFrameForWireStamp(ServerFrame, GuessLocalFrame);
	if (!StampedLocalFrame.IsSet())
	{
		++DiagReconcileOutOfWindow;
		if (bLog)
		{
			UE_CADENCE_LOG(Log, "[reconcile] %ls sf=%llu skipped: no frame this client sent carries that stamp", *GetNameSafe(Action), ServerFrame);
		}
		return;
	}
	const uint64 LocalFrame = StampedLocalFrame.GetValue();

	/** Derived frame as ring key is defensible here (local ring is local-frame keyed), but guarded: offset may move between send and echo. */
	uint64 NewestLocalFrame = 0;
	if (ReadNewestEntry(SourcePlayerId, Action, NewestLocalFrame) == nullptr || LocalFrame > NewestLocalFrame
		|| (NewestLocalFrame - LocalFrame) >= static_cast<uint64>(LocalRingCapacity()))
	{
		++DiagReconcileOutOfWindow;
		if (bLog)
		{
			UE_CADENCE_LOG(Warning, "[reconcile] %ls sf=%llu -> lf=%llu has no local capture to compare (newest lf=%llu). Skipped rather than applied at an unsimulated frame.",
				*GetNameSafe(Action), ServerFrame, LocalFrame, NewestLocalFrame);
		}
		return;
	}

	/** A frame inside the captured window with no entry predated the action's first capture: it was idle. */
	const FCadenceInputEntry* PredictedPtr = ReadEntry(SourcePlayerId, LocalFrame, Action);
	FCadenceInputEntry Predicted = PredictedPtr ? *PredictedPtr : MakeIdleEntry(Action);

	/** The frames sharing the echoed stamp went out as one merged entry, so the echo compares against the same merge. */
	if (MapLocalToServerFrameHook.IsBound())
	{
		for (uint64 Frame = LocalFrame + 1; Frame <= NewestLocalFrame; ++Frame)
		{
			uint64 Stamp = 0;
			if (!GetOrAssignWireStamp(Frame, 0, Stamp) || Stamp != ServerFrame)
			{
				break;
			}
			if (const FCadenceInputEntry* Later = ReadEntry(SourcePlayerId, Frame, Action))
			{
				CadenceMergeInputEntry(Predicted, *Later, IsCumulativeAction(Action));
			}
		}
	}

	/** Edges may legitimately land on another frame (a late edge is carried), so only the level decides. */
	if (IsSameInputLevel(Predicted, Entry))
	{
		return;
	}

	/** Adopted into the local ring so the redundant echoes of this frame compare equal; local edges kept, the server's level taken. */
	FCadenceInputEntry Adopted = Entry;
	Adopted.TriggerEventMask = (Predicted.TriggerEventMask & EdgeEvents) | (Entry.TriggerEventMask & LevelEvents);
	IngestEntry(SourcePlayerId, LocalFrame, Action, Adopted);

	/** The autonomous resim replays the recorder, so the correction has to be in the record to reach prediction. */
	UCadencePlayerInput* Recorder = Cast<UCadencePlayerInput>(LocalPC->PlayerInput);
	const bool bPatched = Recorder != nullptr && Recorder->PatchRecordedFrame(LocalFrame, Action, Entry.Value, Entry.TriggerEventMask);

	int32 NumQueued = 0;
	UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(World);
	if (bPatched && StateCache != nullptr && LocalPC->PlayerState != nullptr)
	{
		/** Slot F is the state frame F starts from, before its input was applied, so the replay of F re-fires the patched input. */
		NumQueued = StateCache->QueueResimForDriver(LocalPC->PlayerState, LocalFrame);
	}

	if (bLog)
	{
		UE_CADENCE_LOG(Log, "[reconcile] %ls lf=%llu sf=%llu local=(%ls|%ls) server=(%ls|%ls) %ls -> %d object(s) queued",
			*GetNameSafe(Action), LocalFrame, ServerFrame,
			*Predicted.Value.ToString(), *UE::Input::LexToString(Predicted.TriggerEventMask),
			*Entry.Value.ToString(), *UE::Input::LexToString(Entry.TriggerEventMask),
			bPatched ? TEXT("PATCHED") : TEXT("ADOPTED (no recorded frame to patch)"), NumQueued);
	}
}

void UCadenceInputSubsystem::CheckRemoteInputMispredict(int32 SourcePlayerId, uint64 ServerFrame, const UInputAction* Action, const FCadenceInputEntry& Entry, bool bResolveUnpredicted)
{
	if (GCadenceInputResimOnRemoteMispredict == 0)
	{
		return;
	}

	/** The entry is about to be ingested into this ring anyway, so finding-or-adding it here allocates nothing extra. */
	FActionRing* Ring = FindOrAddRing(SourcePlayerId, Action);
	if (Ring == nullptr || Ring->AppliedSlots.Num() == 0)
	{
		return;
	}
	const bool bButton = GCadenceInputResimOnLatePress != 0 && Action != nullptr && Action->ValueType == EInputActionValueType::Boolean;
	/** A button's start is judged in every frame the forward pass ran: a frame an earlier mispredict forgot is judged against what the ring resolved for it. */
	const bool bChecksStart = bButton && EnumHasAnyFlags(Entry.TriggerEventMask, ETriggerEvent::Started);

	/** Only a frame the forward pass already passed can have been mispredicted; the redundant window re-sends matching frames every packet. */
	FCadenceInputEntry Predicted;
	const FFrameEntry& Applied = Ring->AppliedSlots[ServerFrame % Ring->AppliedSlots.Num()];
	if (Applied.Frame == ServerFrame)
	{
		Predicted = Applied.Entry;
	}
	else
	{
		/** A replay re-derives its frames from the ring and records no prediction, so for a frame the forward pass has passed what the ring resolved before this entry stood in for one. */
		const FSourceBuffer* SourceBuffer = SourceBuffers.Find(SourcePlayerId);
		const uint64 LastForward = SourceBuffer ? SourceBuffer->LastForwardRingFrame : TNumericLimits<uint64>::Max();
		if (!(bResolveUnpredicted || bChecksStart) || LastForward == TNumericLimits<uint64>::Max() || ServerFrame > LastForward)
		{
			return;
		}
		uint64 SourceFrame = ServerFrame;
		if (!ResolveInputForRingFrame(SourcePlayerId, ServerFrame, Action, ECadenceInputExtrapolation::Unbounded, Predicted, SourceFrame, /*bDecayHeld*/ false, nullptr, /*bSkipDecay*/ true))
		{
			Predicted = MakeIdleEntry(Action);
		}
	}

	/** Level only, with tolerance: a held Triggered against a real Started|Triggered is the same prediction. */
	const bool bSameLevel = IsSameInputLevel(Predicted, Entry);

	/** A release or cancel the forward pass never fired is a mispredict even at the same level: a same-step tap folds it into the level, and edge handlers only ever see it in a replay. */
	const ETriggerEvent EndEdges = ETriggerEvent::Completed | ETriggerEvent::Canceled;
	const bool bUnfiredEndEdge = EnumHasAnyFlags(Entry.TriggerEventMask & ~Predicted.TriggerEventMask, EndEdges);
	/** A button's start in a frame the forward pass raised no start in is one too: only a resim raises it at its own frame, where the states captured since can hold what it did; a resim gives an axis without a level no value, so its start stays carried. */
	const bool bUnfiredStart = bChecksStart && !EnumHasAnyFlags(Predicted.TriggerEventMask, ETriggerEvent::Started);
	if (bSameLevel && !bUnfiredEndEdge && !bUnfiredStart)
	{
		return;
	}

	const bool bOnlyStartMissing = bSameLevel && !bUnfiredEndEdge;
	if (bOnlyStartMissing)
	{
		/** Only the start was missing: the frame's record takes it and the later records stand, so a repeat of it queues nothing more and a level that arrives later for the frame is judged as before. */
		FFrameEntry& Record = Ring->AppliedSlots[ServerFrame % Ring->AppliedSlots.Num()];
		if (Record.Frame == ServerFrame)
		{
			Record.Entry.TriggerEventMask |= ETriggerEvent::Started;
		}
	}
	else
	{
		/** Forget this frame and every later prediction: the resim re-derives them from the ring, and their real entries must not queue it again. */
		for (FFrameEntry& Slot : Ring->AppliedSlots)
		{
			if (Slot.Frame != TNumericLimits<uint64>::Max() && Slot.Frame >= ServerFrame)
			{
				Slot.Frame = TNumericLimits<uint64>::Max();
			}
		}
	}

	UWorld* World = GetWorld();
	uint64 LocalFrame = 0;
	UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(World);
	const AGameStateBase* GameState = World ? World->GetGameState() : nullptr;
	bool bMapped = MapServerToLocalFrame(ServerFrame, LocalFrame);
	/** A button's events are instants, which a resim raises only from a frame that begins at or before them: the step's first frame can begin past the entry's first one. */
	if (bButton && StateCache != nullptr && CadenceIsSubStepInputEnabled() && UCadenceSubsystem::IsVariableFrame(World))
	{
		const float Fraction = Entry.SubStepParts.IsEmpty() ? Entry.SubStepFraction : Entry.SubStepParts[0].Fraction;
		uint64 InstantFrame = 0;
		if (StateCache->MapServerFrameToLocal(UCadenceSubsystem::EncodeStamp(static_cast<int64>(ServerFrame), static_cast<double>(Fraction)), InstantFrame, /*bAtOrBefore*/ true))
		{
			LocalFrame = bMapped ? FMath::Min(LocalFrame, InstantFrame) : InstantFrame;
			bMapped = true;
		}
		else if (bOnlyStartMissing)
		{
			/** No frame at or before the start is held, so no resim can raise it: it is carried. */
			bMapped = false;
		}
	}
	if (!bMapped || StateCache == nullptr || GameState == nullptr)
	{
		return;
	}

	const TObjectPtr<APlayerState>* Source = GameState->PlayerArray.FindByPredicate([SourcePlayerId](const TObjectPtr<APlayerState>& PS)
		{
			return IsInputSourcePlayer(PS) && PS->GetPlayerId() == SourcePlayerId;
		});
	if (Source == nullptr)
	{
		return;
	}

	/** Slot F is the state frame F starts from, before its input was applied, so the replay of F applies the real input. */
	const int32 NumQueued = StateCache->QueueResimForDriver(Source->Get(), LocalFrame);
	if (NumQueued > 0)
	{
		Ring->ResimulatedFromFrame = FMath::Min(Ring->ResimulatedFromFrame, ServerFrame);
	}
	if (GCadenceDebugLogResimInput != 0)
	{
		UE_CADENCE_LOG(Log, "[resim] input MISPREDICT %ls pid=%d sf=%llu lf=%llu predicted=(%ls|%ls) real=(%ls|%ls) -> %d object(s) queued",
			*GetNameSafe(Action), SourcePlayerId, (unsigned long long)ServerFrame, (unsigned long long)LocalFrame,
			*Predicted.Value.ToString(), *UE::Input::LexToString(Predicted.TriggerEventMask),
			*Entry.Value.ToString(), *UE::Input::LexToString(Entry.TriggerEventMask), NumQueued);
	}
}

bool UCadenceInputSubsystem::HasEntryBetween(const FActionRing& Ring, uint64 AfterFrame, uint64 UpToFrame, ETriggerEvent Events)
{
	/** Every held slot rather than the frames in order: a frame further from AfterFrame than the ring's capacity shares its slot with a nearer one. */
	for (const FFrameEntry& Slot : Ring.Slots)
	{
		if (Slot.Frame != TNumericLimits<uint64>::Max() && Slot.Frame > AfterFrame && Slot.Frame <= UpToFrame && EnumHasAnyFlags(Slot.Entry.TriggerEventMask, Events))
		{
			return true;
		}
	}
	return false;
}

void UCadenceInputSubsystem::CarryLateEndEdges(int32 SourcePlayerId, uint64 ServerFrame, const UInputAction* Action, ETriggerEvent MissedEnds, const FCadenceInputEntry& Arrived)
{
	MissedEnds &= EndEvents;
	if (MissedEnds == ETriggerEvent::None || Action == nullptr)
	{
		return;
	}
	FActionRing* Ring = FindOrAddRing(SourcePlayerId, Action);
	if (Ring == nullptr)
	{
		return;
	}

	/** A later frame the proxy already ran started a new activation: carrying this frame's end now would end that one instead; the Verse forward and the fan-out path both arrive here. */
	const uint64 CurrentFrame = ToRingFrame(SourcePlayerId, UCadenceSubsystem::GetCadenceFrameNumber(GetWorld()));
	if (HasEntryBetween(*Ring, ServerFrame, CurrentFrame, ETriggerEvent::Started))
	{
		return;
	}

	/** A zero value and no level of its own: the frame it fires in integrates its own level, this only ends the activation a consumer still holds. A replay that fires the edge at its instant before the carry is raised takes it out of the carry (DropCarriedInputResimulated). */
	Ring->NoteCarriedFrame(ServerFrame, Ring->PendingLateInput.IsSet());
	if (!Ring->PendingLateInput.IsSet())
	{
		Ring->PendingLateInput = MakeIdleEntry(Action);
	}
	/** The end keeps how long the activation lasted, as the entry that brought it says: a handler of the end event reads the hold's duration from it. */
	FCadenceInputEntry& Late = Ring->PendingLateInput.GetValue();
	Late.TriggerEventMask |= MissedEnds;
	Late.ElapsedProcessedTime = FMath::Max(Late.ElapsedProcessedTime, Arrived.ElapsedProcessedTime);
	Late.ElapsedTriggeredTime = FMath::Max(Late.ElapsedTriggeredTime, Arrived.ElapsedTriggeredTime);
	Ring->PendingLateInputFrame = (Ring->PendingLateInputFrame == TNumericLimits<uint64>::Max()) ? ServerFrame : FMath::Max(Ring->PendingLateInputFrame, ServerFrame);
	UE_CLOGF(GCadenceDebugLogSimProxyInput != 0, LogCadence, Log, "[simproxy] late end edge carried %ls pid=%d sf=%llu edges=%ls",
		*GetNameSafe(Action), SourcePlayerId, (unsigned long long)ServerFrame, *UE::Input::LexToString(MissedEnds));
}

void UCadenceInputSubsystem::DropCarriedInputResimulated(int32 SourcePlayerId, const UInputAction* Action, uint64 RingFrame, const FCadenceStepSpan* Span, const FCadenceInputEntry& Resimulated)
{
	FSourceBuffer* SourceBuffer = SourceBuffers.Find(SourcePlayerId);
	FActionRing* Ring = SourceBuffer ? SourceBuffer->Actions.Find(TObjectKey<const UInputAction>(Action)) : nullptr;
	if (Ring == nullptr || !Ring->PendingLateInput.IsSet())
	{
		return;
	}
	/** The steps whose input this replayed frame or span fired, against the steps the carry holds input of. */
	const uint64 FirstStep = (Span != nullptr) ? static_cast<uint64>(FMath::FloorToInt64(FMath::Max(Span->EdgesStart(), 0.0))) : RingFrame;
	/** A span ends before its End: one that ends on a step's start fired nothing of that step. */
	const uint64 LastStep = (Span != nullptr) ? static_cast<uint64>(FMath::Max(FMath::CeilToInt64(Span->End) - 1, int64(0))) : RingFrame;
	if (Ring->CarriedLastFrame < FirstStep || Ring->CarriedFirstFrame > LastStep)
	{
		return;
	}
	/** Only what the replay fired: an edge it did not fire, one before the restored state's instant for instance, still reaches its handlers through the carry. A cumulative amount is delivered with its Triggered. */
	const bool bCumulative = IsCumulativeAction(Action);
	FCadenceInputEntry& Pending = Ring->PendingLateInput.GetValue();
	const ETriggerEvent Delivered = Resimulated.TriggerEventMask & Pending.TriggerEventMask & (EdgeEvents | (bCumulative ? ETriggerEvent::Triggered : ETriggerEvent::None));
	if (Delivered == ETriggerEvent::None)
	{
		return;
	}
	/** A level whose edge the replay delivered has nothing left to bring: the frame the carry fires in resolves its own level from the ring. */
	Pending.TriggerEventMask &= ~(Delivered | (bCumulative ? ETriggerEvent::None : LevelEvents));
	if (bCumulative && EnumHasAnyFlags(Delivered, ETriggerEvent::Triggered))
	{
		/** The amounts at the instants the replay fired leave the carry: a span's from where its edges start to its end, a whole frame's otherwise. Those of the other instants stay, with their Triggered. */
		const double FiredFrom = (Span != nullptr) ? Span->EdgesStart() : static_cast<double>(RingFrame);
		const double FiredTo = (Span != nullptr) ? Span->End : static_cast<double>(RingFrame + 1);
		FVector AmountLeft = FVector::ZeroVector;
		for (int32 Index = Ring->CarriedAmounts.Num() - 1; Index >= 0; --Index)
		{
			if (Ring->CarriedAmounts[Index].Key >= FiredFrom && Ring->CarriedAmounts[Index].Key < FiredTo)
			{
				Ring->CarriedAmounts.RemoveAt(Index, EAllowShrinking::No);
			}
			else
			{
				AmountLeft += Ring->CarriedAmounts[Index].Value;
			}
		}
		Pending.Value = FInputActionValue(Pending.Value.GetValueType(), AmountLeft);
		Pending.TriggerEventMask |= AmountLeft.IsZero() ? ETriggerEvent::None : ETriggerEvent::Triggered;
	}
	UE_CLOGF(GCadenceDebugLogSimProxyInput != 0, LogCadence, Log, "[simproxy] carried input %ls pid=%d delivered by a replay: %ls leave the carry, %ls stay",
		*GetNameSafe(Action), SourcePlayerId, *UE::Input::LexToString(Delivered), *UE::Input::LexToString(Pending.TriggerEventMask));
	if (Pending.TriggerEventMask == ETriggerEvent::None)
	{
		Ring->PendingLateInput.Reset();
	}
}

void UCadenceInputSubsystem::StageLateInput(int32 SourcePlayerId, uint64 ClientFrame)
{
	FSourceBuffer* SourceBuffer = SourceBuffers.Find(SourcePlayerId);
	if (SourceBuffer == nullptr)
	{
		return;
	}
	const bool bLog = GCadenceDebugLogSimProxyInput != 0;
	for (TPair<TObjectKey<const UInputAction>, FActionRing>& Pair : SourceBuffer->Actions)
	{
		FActionRing& Ring = Pair.Value;
		if (Ring.PendingLateInput.IsSet())
		{
			Ring.LateFiring = Ring.PendingLateInput;
			Ring.LateFiringFrame = ClientFrame;
			Ring.PendingLateInput.Reset();
			Ring.PendingLateInputFrame = TNumericLimits<uint64>::Max();
			UE_CLOGF(bLog, LogCadence, Log, "[simproxy] late input %ls pid=%d fires in lf=%llu events=%ls", *GetNameSafe(Pair.Key.ResolveObjectPtr()), SourcePlayerId, (unsigned long long)ClientFrame, *UE::Input::LexToString(Ring.LateFiring.GetValue().TriggerEventMask));
		}
		else if (Ring.LateFiringFrame != ClientFrame)
		{
			Ring.LateFiring.Reset();
			Ring.LateFiringFrame = TNumericLimits<uint64>::Max();
		}
	}
}

bool UCadenceInputSubsystem::MergeStagedLateInput(int32 SourcePlayerId, const UInputAction* Action, uint64 ClientFrame, FCadenceInputEntry& InOutEntry)
{
	FActionRing* Ring = FindOrAddRing(SourcePlayerId, Action);
	if (Ring == nullptr || !Ring->LateFiring.IsSet() || Ring->LateFiringFrame != ClientFrame)
	{
		return false;
	}
	/** A new activation starting in this frame supersedes the end carried from the one before it. */
	if (EnumHasAnyFlags(InOutEntry.TriggerEventMask, ETriggerEvent::Started) && EnumHasAnyFlags(Ring->LateFiring.GetValue().TriggerEventMask, EndEvents))
	{
		Ring->LateFiring.GetValue().TriggerEventMask &= ~EndEvents;
		if (Ring->LateFiring.GetValue().TriggerEventMask == ETriggerEvent::None)
		{
			Ring->LateFiring.Reset();
			Ring->LateFiringFrame = TNumericLimits<uint64>::Max();
			return false;
		}
	}
	/** The frame's own entry brings its value and level; the carry adds its events and, for an end with no level after it, how long the ended activation lasted. */
	const FCadenceInputEntry Carried = Ring->LateFiring.GetValue();
	FCadenceInputEntry Late = Carried;
	CadenceMergeInputEntry(Late, InOutEntry, IsCumulativeAction(Action));
	if (EnumHasAnyFlags(Carried.TriggerEventMask, EndEvents) && !EnumHasAnyFlags(InOutEntry.TriggerEventMask, LevelEvents))
	{
		Late.ElapsedProcessedTime = Carried.ElapsedProcessedTime;
		Late.ElapsedTriggeredTime = Carried.ElapsedTriggeredTime;
	}
	InOutEntry = Late;
	return true;
}

bool UCadenceInputSubsystem::ValidateServerInput(int32 SourcePlayerId, const UInputAction* Action, uint64 Frame, FCadenceInputEntry& InOutEntry) const
{
	if (ValidateServerInputHook.IsBound() && !ValidateServerInputHook.Execute(SourcePlayerId, Action, Frame, InOutEntry))
	{
		return false;
	}

	/** ForceInputCorrection (dev override) halves values for reconcile path testing. */
	if (GCadenceDebugForceInputCorrection != 0 && IsEntryActive(InOutEntry))
	{
		const FVector Halved = InOutEntry.Value.Get<FVector>() * 0.5f;
		InOutEntry.Value = FInputActionValue(InOutEntry.Value.GetValueType(), Halved);
	}
	return true;
}

UCadenceInputSubsystem::FApplyTarget UCadenceInputSubsystem::ResolveApplyTarget(int32 SourcePlayerId, APawn* Pawn)
{
	if (Pawn == nullptr)
	{
		return FApplyTarget();
	}

	/** Keyed by (player, pawn): two pawns of one id (or a stale id) must never share, and so thrash, one context. Copied by value; cannot hold a reference across FireBuffered. */
	for (FCadenceApplyContext& Context : ApplyContexts)
	{
		if (Context.SourcePlayerId == SourcePlayerId && Context.BoundPawn.Get() == Pawn)
		{
			/** Component was GC'd or destroyed; rebuild it. */
			if (!IsValid(Context.InputComponent))
			{
				RebuildApplyContext(Context, Pawn);
			}
			return FApplyTarget{ Context.InputComponent.Get() };
		}
	}

	FCadenceApplyContext& NewContext = ApplyContexts.AddDefaulted_GetRef();
	NewContext.SourcePlayerId = SourcePlayerId;
	RebuildApplyContext(NewContext, Pawn);
	return FApplyTarget{ NewContext.InputComponent.Get() };
}

void UCadenceInputSubsystem::RebuildApplyContext(FCadenceApplyContext& Context, APawn* Pawn)
{
	LLM_SCOPE_BYTAG(Cadence_Input);
	/** Destroy old component (outered to previous pawn) to prevent accumulating stale components across repossession cycles. */
	if (UEnhancedInputComponent* PreviousComponent = Context.InputComponent)
	{
		Context.InputComponent = nullptr;
		if (IsValid(PreviousComponent))
		{
			PreviousComponent->DestroyComponent();
		}
	}

	Context.BoundPawn = Pawn;

	/** System-owned EIC holding Blueprint bindings; manually dispatched from buffer, not registered or ticked. */
	UEnhancedInputComponent* InputComponent = NewObject<UEnhancedInputComponent>(Pawn);
	UInputDelegateBinding::BindInputDelegatesWithSubojects(Pawn, InputComponent);
	Context.InputComponent = InputComponent;

}

void UCadenceInputSubsystem::GatherBoundActions(const UEnhancedInputComponent* Component, TArray<const UInputAction*>& OutActions)
{
	OutActions.Reset();
	if (Component == nullptr)
	{
		return;
	}

	for (const TUniquePtr<FEnhancedInputActionEventBinding>& Binding : Component->GetActionEventBindings())
	{
		if (!Binding)
		{
			continue;
		}
		if (const UInputAction* Action = Binding->GetAction())
		{
			OutActions.AddUnique(Action);
		}
	}
}

void UCadenceInputSubsystem::CaptureAndSendLocalInput(uint64 CadenceFrame)
{
	check(IsInGameThread());
	UE::Cadence::FCadencePerfScope SendScope(PerfCounters, UE::Cadence::EPerfPhase::InputSend);

	if (GCadenceInputEnable == 0)
	{
		return;
	}

	UWorld* World = GetWorld();
	if (World == nullptr)
	{
		return;
	}

	/** Every LOCAL controller, not just first; split-screen players each have their own input/PlayerId/ring. */
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		APlayerController* PC = It->Get();
		if (PC != nullptr && PC->IsLocalController())
		{
			CaptureAndSendForController(PC, CadenceFrame);
		}
	}
}

bool UCadenceInputSubsystem::IsInputEnabled()
{
	return GCadenceInputEnable != 0;
}

bool UCadenceInputSubsystem::SendsInputFor(const APlayerController* PC) const
{
	int32 TickOffset = 0;
	return ResolveInputSendChannel(PC, TickOffset) != nullptr;
}

bool UCadenceInputSubsystem::SendsActionFor(const APlayerController* PC, const UInputAction* Action) const
{
	int32 TickOffset = 0;
	ACadenceClientManager* Manager = ResolveInputSendChannel(PC, TickOffset);
	if (Manager == nullptr || Action == nullptr)
	{
		return false;
	}
	if (GCadenceInputFilterBySubscription == 0)
	{
		return true;
	}

	/** Before the subscription array first arrives everything is sent, as the capture does. */
	const FCadenceInputSubscriptionArray& Subscriptions = Manager->GetInputSubscriptions();
	return Subscriptions.Num() == 0 || Subscriptions.GetSubscribedEvents(Action) != ETriggerEvent::None;
}

ACadenceClientManager* UCadenceInputSubsystem::ResolveInputSendChannel(const APlayerController* PC, int32& OutTickOffset) const
{
	if (GCadenceInputEnable == 0 || PC == nullptr || !PC->IsLocalController())
	{
		return nullptr;
	}

	/** No recorder means nothing is captured to send. */
	if (Cast<UCadencePlayerInput>(PC->PlayerInput) == nullptr || PC->PlayerState == nullptr || !UE::Cadence::IsAssignedPlayerId(PC->PlayerState->GetPlayerId()))
	{
		return nullptr;
	}

	/** Only remote clients send; listen-server host is authoritative (fan-out picks its ring up anyway). */
	UWorld* World = PC->GetWorld();
	if (World == nullptr || World->GetNetMode() != NM_Client)
	{
		return nullptr;
	}

	const UCadenceSubsystem* Cadence = World->GetSubsystem<UCadenceSubsystem>();
	ACadenceClientManager* Manager = Cadence ? Cadence->GetLocalClientManager() : nullptr;
	if (Manager == nullptr)
	{
		return nullptr;
	}

	/** With a driver mapping the stamps come from it, once the server frame is known; without one the tick offset must be known. */
	const TOptional<int32> TickOffset = UE::Cadence::GetTickOffset(World);
	if (MapLocalToServerFrameHook.IsBound())
	{
		if (UCadenceSubsystem::GetCadenceServerFrameNumber(World) == 0)
		{
			return nullptr;
		}
		OutTickOffset = TickOffset.Get(0);
		return Manager;
	}
	if (!TickOffset.IsSet())
	{
		return nullptr;
	}

	OutTickOffset = TickOffset.GetValue();
	return Manager;
}

void UCadenceInputSubsystem::CaptureAndSendForController(APlayerController* PC, uint64 CadenceFrame)
{
	/** Recorder is CadenceInput plugin's player input class; absent if not installed. */
	UCadencePlayerInput* Recorder = Cast<UCadencePlayerInput>(PC->PlayerInput);
	if (Recorder == nullptr)
	{
		return;
	}

	/** Ring source key may not have replicated yet during warm-up. */
	const APlayerState* PS = PC->PlayerState;
	const int32 SourceId = PS ? PS->GetPlayerId() : INDEX_NONE;
	if (!UE::Cadence::IsAssignedPlayerId(SourceId))
	{
		return;
	}

	/** FrameRecord absent if recorder ran no tick (trimmed or suppressed); present with zero events if idle tick. */
	const FCadenceInputFrameRecord* FrameRecord = nullptr;
	for (const FCadenceInputFrameRecord& Candidate : Recorder->GetRecordedFrames())
	{
		if (Candidate.CadenceFrame == CadenceFrame)
		{
			FrameRecord = &Candidate;
			break;
		}
	}

	/** One entry per action: mask is OR of all events (preserves same-frame tap); server replays what client saw. */
	TMap<const UInputAction*, FCadenceInputEntry> Captured;
	if (FrameRecord != nullptr)
	{
		for (const FCadenceInputEventRecord& Event : FrameRecord->Events)
		{
			const UInputAction* Action = Event.Action;
			if (Action == nullptr)
			{
				continue;
			}

			/** A same-tick tap reports Completed last with the released value; the value the press delivered is the Started/Triggered one. */
			FCadenceInputEntry& Entry = Captured.FindOrAdd(Action);
			const bool bHasPressValue = EnumHasAnyFlags(Entry.TriggerEventMask, ETriggerEvent::Started | ETriggerEvent::Triggered);
			const bool bIsPressEvent = Event.TriggerEvent == ETriggerEvent::Started || Event.TriggerEvent == ETriggerEvent::Triggered;
			Entry.TriggerEventMask |= Event.TriggerEvent;
			if (bIsPressEvent || !bHasPressValue)
			{
				Entry.Value = Event.ActionInstance.GetValue();
				Entry.ElapsedProcessedTime = Event.ActionInstance.GetElapsedTime();
				Entry.ElapsedTriggeredTime = Event.ActionInstance.GetTriggeredTime();
			}
		}
	}

	/** Explicit idle entries for all known actions: released key would otherwise hold forward indefinitely. */
	TArray<const UInputAction*> KnownActions;
	GatherSourceActions(SourceId, KnownActions);
	for (const UInputAction* Action : KnownActions)
	{
		if (!Captured.Contains(Action))
		{
			Captured.Add(Action, FCadenceInputEntry());
		}
	}

	if (Captured.IsEmpty())
	{
		return;
	}

	/** Local ring is LOCAL-frame keyed; nothing derived from tick offset ever persisted. */
	for (const TPair<const UInputAction*, FCadenceInputEntry>& Pair : Captured)
	{
		IngestEntry(SourceId, CadenceFrame, Pair.Key, Pair.Value);
	}

	int32 TickOffset = 0;
	ACadenceClientManager* Manager = ResolveInputSendChannel(PC, TickOffset);
	if (Manager == nullptr)
	{
		return;
	}

	const bool bLog = GCadenceDebugLogInput != 0;
	const int32 ReplWindow = GetCadenceReplicationWindow();
	const uint64 WindowSpan = static_cast<uint64>(ReplWindow) - 1;
	uint64 FirstFrame = (CadenceFrame > WindowSpan) ? (CadenceFrame - WindowSpan) : 0;

	/** With a driver mapping several frames share a step, so the window counts stamps, not frames, bounded so a stream with no stamps yet stays short. */
	if (MapLocalToServerFrameHook.IsBound())
	{
		int32 StampsCovered = 0;
		TOptional<uint64> LastStamp;
		FirstFrame = CadenceFrame;
		for (uint64 Frame = CadenceFrame; ; --Frame)
		{
			uint64 Stamp = 0;
			if (GetOrAssignWireStamp(Frame, TickOffset, Stamp) && (!LastStamp.IsSet() || LastStamp.GetValue() != Stamp))
			{
				if (++StampsCovered > ReplWindow)
				{
					break;
				}
				LastStamp = Stamp;
			}
			FirstFrame = Frame;
			if (Frame == 0 || (CadenceFrame - Frame) >= static_cast<uint64>(ReplWindow) * 16)
			{
				break;
			}
		}
	}

	/** Read window from ring (not side buffer); each frame keeps the stamp it was first sent with. */
	const bool bFilter = GCadenceInputFilterBySubscription != 0;
	const FCadenceInputSubscriptionArray& Subscriptions = Manager->GetInputSubscriptions();
	FCadenceNetInputBatch Batch;
	for (const TPair<const UInputAction*, FCadenceInputEntry>& Pair : Captured)
	{
		const UInputAction* Action = Pair.Key;
		/** Before the subscription array first arrives the client cannot tell what the server applies, so it sends everything by object reference rather than dropping a joining player's first frames. */
		const bool bSubscribed = !bFilter || Subscriptions.Num() == 0 || Subscriptions.GetSubscribedEvents(Action) != ETriggerEvent::None;

		FCadenceNetInputActionWindow& Window = Batch.Windows.AddDefaulted_GetRef();
		Window.Action = Action;
		bool bWindowActive = false;

		/** Frames sharing a stamp are one wire entry, since the wire carries one entry per server frame and the server applies a step once. */
		TOptional<uint64> MergedStamp;
		FCadenceInputEntry Merged;
		auto FlushMerged = [&Window, &Merged, &MergedStamp, &bWindowActive, Action]()
		{
			if (MergedStamp.IsSet())
			{
				Window.Entries.Add(MakeNetEntry(MergedStamp.GetValue(), Merged, *Action));
				bWindowActive |= IsEntryActive(Merged);
				MergedStamp.Reset();
			}
		};
		/** Sub-step input: each frame's fraction of its step goes into the merged entry, against the frame before it. */
		const bool bSubStep = CadenceIsSubStepInputEnabled() && MapLocalFrameToStepFractionHook.IsBound();
		const bool bCumulative = IsCumulativeAction(Action);
		const FCadenceInputEntry* PreviousHistoric = (bSubStep && FirstFrame > 0) ? ReadEntry(SourceId, ToRingFrame(SourceId, FirstFrame - 1), Action) : nullptr;
		for (uint64 Frame = FirstFrame; Frame <= CadenceFrame; ++Frame)
		{
			const FCadenceInputEntry* Historic = ReadEntry(SourceId, ToRingFrame(SourceId, Frame), Action);
			uint64 Stamp = 0;
			if (Historic == nullptr || !GetOrAssignWireStamp(Frame, TickOffset, Stamp))
			{
				continue;
			}
			float Fraction = 0.0f;
			if (bSubStep && !MapLocalFrameToStepFractionHook.Execute(Frame, Fraction))
			{
				Fraction = 0.0f;
			}

			if (MergedStamp.IsSet() && MergedStamp.GetValue() == Stamp)
			{
				CadenceMergeInputEntry(Merged, *Historic, bCumulative);
			}
			else
			{
				FlushMerged();
				MergedStamp = Stamp;
				Merged = *Historic;
				Merged.SubStepFraction = 0.0f;
				Merged.SubStepParts.Reset();
			}
			if (bSubStep)
			{
				CadenceSubStepAddFrame(Merged, PreviousHistoric, *Historic, Fraction, bCumulative);
				if (!bCumulative)
				{
					CadenceSubStepAddLevelPart(Merged, PreviousHistoric, *Historic, Fraction);
				}
			}
			PreviousHistoric = Historic;
		}
		FlushMerged();

		/** GATED ON ACTIVITY: send only if active; idle frames send nothing to save bandwidth. */
		if (!bWindowActive || Window.Entries.IsEmpty() || !bSubscribed)
		{
			if (bWindowActive && !bSubscribed)
			{
				++NetStats.WindowsFilteredUnsubscribed;
				if (!LoggedUnsubscribedActions.Contains(Action))
				{
					LoggedUnsubscribedActions.Add(Action);
					UE_CADENCE_LOG(Log, "[client] %ls is not subscribed by the server, so its input is not sent (cadence.Input.FilterBySubscription). "
						"A server consumer that binds no input sink must call UCadenceInputSubsystem::AddServerInputSubscription.", *GetNameSafe(Action));
				}
			}
			Batch.Windows.Pop(EAllowShrinking::No);
			continue;
		}

		if (bLog)
		{
			uint64 HeadStamp = 0;
			GetOrAssignWireStamp(CadenceFrame, TickOffset, HeadStamp);
			UE_CADENCE_LOG(Log, "[client] send %ls pid=%d lf=%llu sf=%llu x%d = (%ls | %ls)",
				*GetNameSafe(Action), SourceId, (unsigned long long)CadenceFrame,
				(unsigned long long)HeadStamp, Window.Entries.Num(),
				*Pair.Value.Value.ToString(),
				/** Event is a MASK; LexToString renders "Started|Triggered", not a raw number. */
				*UE::Input::LexToString(Pair.Value.TriggerEventMask));
		}
	}

	/** A tick-offset snap can give a re-sent frame a stamp at or below its neighbour's; the wire format needs rising frames. */
	Batch.TrimToWireLimits();
	if (Batch.Windows.IsEmpty() || !ensure(Batch.IsWithinWireLimits()))
	{
		return;
	}

	/** Network-side drop forcing: simulate unreliable packet loss to test redundancy window. */
	const int32 DropPercent = FMath::Clamp(GCadenceDebugDropInputPercent, 0, 100);
	if (DropPercent > 0 && FMath::RandRange(1, 100) <= DropPercent)
	{
		return;
	}

	Manager->FillSubscriptionIds(Batch);
	++NetStats.BatchesSent;
	NetStats.WindowsSent += Batch.Windows.Num();
	NetStats.EntriesSent += Batch.NumEntries();
	for (const FCadenceNetInputActionWindow& Window : Batch.Windows)
	{
		NetStats.WindowsSentById += Window.SubscriptionId != INDEX_NONE ? 1 : 0;
	}

	/** SourceId identifies which local player this is; one manager fronts whole connection. */
	Manager->ServerReceiveCadenceInput(SourceId, Batch);
}

bool UCadenceInputSubsystem::GetOrAssignWireStamp(uint64 LocalFrame, int32 TickOffset, uint64& OutStamp)
{
	if (WireStamps.Num() != LocalRingCapacity())
	{
		LLM_SCOPE_BYTAG(Cadence_Input);
		WireStamps.Reset();
		WireStamps.SetNum(LocalRingCapacity());
	}

	FWireStamp& Slot = WireStamps[LocalFrame % static_cast<uint64>(WireStamps.Num())];
	if (Slot.LocalFrame != LocalFrame)
	{
		uint64 Mapped = 0;
		if (MapLocalToServerFrameHook.IsBound())
		{
			/** A frame the driver cannot stamp yet is left unassigned, so a later send can still stamp it. */
			if (!MapLocalToServerFrameHook.Execute(LocalFrame, Mapped))
			{
				return false;
			}
		}
		else
		{
			Mapped = CadenceToServerFrame(LocalFrame, TickOffset);
		}
		Slot.LocalFrame = LocalFrame;
		Slot.ServerFrame = Mapped;
	}
	OutStamp = Slot.ServerFrame;
	return true;
}

TOptional<uint64> UCadenceInputSubsystem::FindLocalFrameForWireStamp(uint64 ServerFrame, uint64 GuessLocalFrame) const
{
	if (WireStamps.IsEmpty())
	{
		return TOptional<uint64>();
	}

	const FWireStamp& Guess = WireStamps[GuessLocalFrame % static_cast<uint64>(WireStamps.Num())];
	if (Guess.LocalFrame == GuessLocalFrame && Guess.ServerFrame == ServerFrame)
	{
		return GuessLocalFrame;
	}

	/** Only after a tick-offset snap: the in-flight frames were stamped with the old offset. */
	for (const FWireStamp& Stamp : WireStamps)
	{
		if (Stamp.LocalFrame != TNumericLimits<uint64>::Max() && Stamp.ServerFrame == ServerFrame)
		{
			return Stamp.LocalFrame;
		}
	}
	return TOptional<uint64>();
}

void UCadenceInputSubsystem::GatherSourceActions(int32 SourcePlayerId, TArray<const UInputAction*>& OutActions) const
{
	OutActions.Reset();

	const FSourceBuffer* SourceBuffer = SourceBuffers.Find(SourcePlayerId);
	if (SourceBuffer == nullptr)
	{
		return;
	}

	for (const TPair<TObjectKey<const UInputAction>, FActionRing>& Pair : SourceBuffer->Actions)
	{
		/** ResolveObjectPtr handles destroyed actions (stale keys); raw cast would log null name. */
		if (const UInputAction* Action = Pair.Key.ResolveObjectPtr())
		{
			OutActions.Add(Action);
		}
	}
}

FCadenceInputActionInstance& UCadenceInputSubsystem::GetDispatchInstance(const UInputAction* Action)
{
	if (const TUniquePtr<FCadenceInputActionInstance>* Found = DispatchInstances.Find(Action); Found != nullptr && Found->IsValid())
	{
		return **Found;
	}

	LLM_SCOPE_BYTAG(Cadence_Input);
	TUniquePtr<FCadenceInputActionInstance>& Instance = DispatchInstances.FindOrAdd(Action);
	if (!Instance.IsValid())
	{
		Instance = MakeUnique<FCadenceInputActionInstance>(Action);
	}
	return *Instance;
}

int32 UCadenceInputSubsystem::FireBuffered(UEnhancedInputComponent* EIC, const UInputAction* Action, const FCadenceInputEntry& Entry)
{
	/** Idle: no event, nothing to fire. */
	if (EIC == nullptr || Action == nullptr || Entry.TriggerEventMask == ETriggerEvent::None)
	{
		return 0;
	}

	/** Snapshot (cloned, as stock EI does) before any executes: a handler can bind on this component, reallocating the array, or destroy it. */
	TArray<TPair<ETriggerEvent, TUniquePtr<FEnhancedInputActionEventBinding>>, TInlineAllocator<4>> Bindings;
	for (const ETriggerEvent Event : FiringOrder)
	{
		if (!EnumHasAnyFlags(Entry.TriggerEventMask, Event))
		{
			continue;
		}
		for (const TUniquePtr<FEnhancedInputActionEventBinding>& Binding : EIC->GetActionEventBindings())
		{
			if (Binding && Binding->GetAction() == Action && Binding->GetTriggerEvent() == Event)
			{
				Bindings.Emplace(Event, Binding->Clone());
			}
		}
	}
	if (Bindings.IsEmpty())
	{
		return 0;
	}

	/** The instance is reused, so every field a binding reads is set again. */
	FCadenceInputActionInstance& Instance = GetDispatchInstance(Action);
	Instance.SetValue(Entry.Value);
	Instance.SetElapsedTimes(Entry.ElapsedProcessedTime, Entry.ElapsedTriggeredTime);
	Instance.SetLastTriggeredWorldTime(0.0f);

	for (const TPair<ETriggerEvent, TUniquePtr<FEnhancedInputActionEventBinding>>& Binding : Bindings)
	{
		/** Reassigned per binding: handler must observe correct TriggerEvent (Started, not collapsed Triggered), and a nested dispatch may have reused the instance. */
		Instance.SetTriggerEvent(Binding.Key);
		Binding.Value->Execute(Instance);
	}
	return Bindings.Num();
}
