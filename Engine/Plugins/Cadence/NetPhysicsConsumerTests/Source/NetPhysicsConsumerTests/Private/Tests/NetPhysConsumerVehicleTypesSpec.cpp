// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ChaosVehicleManagerAsyncCallback.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Misc/AutomationTest.h"
#include "NetPhysTestSpec.h"
#include "UObject/CoreNet.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Consumer, the network data types of the wheeled Chaos vehicle: what an input and a state hold after a trip through their serializer, and what they hold between two known frames. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysConsumerVehicleTypesSpec, "Consumer.Engine.Types", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** An input with a value of its own in every field. */
	static FNetworkVehicleInputs MakeInput(int32 Frame, float Scale);
	/** A state of two wheels with a value of its own in every field. */
	static FNetworkVehicleStates MakeState(int32 Frame, float Scale);
END_DEFINE_NETPHYSICS_SPEC(FNetPhysConsumerVehicleTypesSpec)

FNetworkVehicleInputs FNetPhysConsumerVehicleTypesSpec::MakeInput(int32 Frame, float Scale)
{
	FNetworkVehicleInputs Input;
	Input.ServerFrame = Frame;
	Input.LocalFrame = Frame;
	Input.VehicleInputs.SteeringInput = -0.25f * Scale;
	Input.VehicleInputs.ThrottleInput = 0.5f * Scale;
	Input.VehicleInputs.BrakeInput = 0.125f * Scale;
	Input.VehicleInputs.PitchInput = 0.0625f * Scale;
	Input.VehicleInputs.RollInput = -0.0625f * Scale;
	Input.VehicleInputs.YawInput = 0.03125f * Scale;
	Input.VehicleInputs.HandbrakeInput = 1.0f * Scale;
	Input.VehicleInputs.ParkingEnabled = true;
	Input.VehicleInputs.GearUpInput = true;
	Input.VehicleInputs.GearDownInput = false;
	Input.VehicleInputs.TransmissionType = 1;
	Input.TransmissionChangeTime = 0.25f * Scale;
	Input.TransmissionCurrentGear = 2;
	Input.TransmissionTargetGear = 3;
	return Input;
}

FNetworkVehicleStates FNetPhysConsumerVehicleTypesSpec::MakeState(int32 Frame, float Scale)
{
	FNetworkVehicleStates State;
	State.ServerFrame = Frame;
	State.LocalFrame = Frame;
	State.StateLastVelocity = FVector(100.0, -20.0, 5.0) * Scale;
	State.EngineOmega = 100.0f * Scale;
	State.WheelsOmega = { 10.0f * Scale, 12.0f * Scale };
	State.WheelsAngularPosition = { 1.0f * Scale, 2.0f * Scale };
	State.SuspensionLastDisplacement = { 3.0f * Scale, 4.0f * Scale };
	State.SuspensionLastSpringLength = { 5.0f * Scale, 6.0f * Scale };
	State.SuspensionAveragedCount = { 1, 1 };
	State.SuspensionAveragedNum = { 1, 1 };
	State.SuspensionAveragedLength = { 7.0f * Scale, 8.0f * Scale };
	return State;
}

void FNetPhysConsumerVehicleTypesSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("U-SER-07a Wheeled vehicle input round trip"), [this]()
		{
			FNetworkVehicleInputs Source = MakeInput(120, 1.0f);
			FNetBitWriter Writer(nullptr, 4096);
			bool bSaved = true;
			Source.NetSerialize(Writer, nullptr, bSaved);
			FNetBitReader Reader(nullptr, Writer.GetData(), Writer.GetNumBits());
			FNetworkVehicleInputs Loaded;
			bool bLoaded = true;
			Loaded.NetSerialize(Reader, nullptr, bLoaded);
			LogValue(TEXT("Bits"), static_cast<double>(Writer.GetNumBits()));
			Check(TEXT("U-SER-07a.1"), bSaved && bLoaded && !Writer.IsError() && !Reader.IsError() && Reader.GetBitsLeft() == 0,
				FString::Printf(TEXT("the input was written in %lld bits and read back with %lld bits left over and no archive error (all bits read expected)"), Writer.GetNumBits(), Reader.GetBitsLeft()));
			Check(TEXT("U-SER-07a.2"), Loaded.ServerFrame == Source.ServerFrame, FString::Printf(TEXT("the input read back is of server frame %d (%d written)"), Loaded.ServerFrame, Source.ServerFrame));
			const FControlInputs& Left = Loaded.VehicleInputs;
			const FControlInputs& Right = Source.VehicleInputs;
			Check(TEXT("U-SER-07a.3"), Left.SteeringInput == Right.SteeringInput && Left.ThrottleInput == Right.ThrottleInput && Left.BrakeInput == Right.BrakeInput && Left.PitchInput == Right.PitchInput
				&& Left.RollInput == Right.RollInput && Left.YawInput == Right.YawInput && Left.HandbrakeInput == Right.HandbrakeInput,
				FString::Printf(TEXT("the input read back has steering %.4f, throttle %.4f, brake %.4f and handbrake %.4f (%.4f, %.4f, %.4f and %.4f written; pitch, roll and yaw compared too)"),
					Left.SteeringInput, Left.ThrottleInput, Left.BrakeInput, Left.HandbrakeInput, Right.SteeringInput, Right.ThrottleInput, Right.BrakeInput, Right.HandbrakeInput));
			Check(TEXT("U-SER-07a.4"), Left.ParkingEnabled == Right.ParkingEnabled && Left.GearUpInput == Right.GearUpInput && Left.GearDownInput == Right.GearDownInput && Left.TransmissionType == Right.TransmissionType
				&& Loaded.TransmissionChangeTime == Source.TransmissionChangeTime && Loaded.TransmissionCurrentGear == Source.TransmissionCurrentGear && Loaded.TransmissionTargetGear == Source.TransmissionTargetGear,
				FString::Printf(TEXT("the input read back has the current gear %d, the target gear %d, the change time %.3f and the transmission type %d (%d, %d, %.3f and %d written; parking and the gear flags compared too)"),
					Loaded.TransmissionCurrentGear, Loaded.TransmissionTargetGear, Loaded.TransmissionChangeTime, Left.TransmissionType, Source.TransmissionCurrentGear, Source.TransmissionTargetGear, Source.TransmissionChangeTime, Right.TransmissionType));
			RecorderHash.Add(static_cast<double>(Writer.GetNumBits()));
		});

		Case(TEXT("U-SER-07b Wheeled vehicle state round trip"), [this]()
		{
			FNetworkVehicleStates Source = MakeState(120, 1.0f);
			FNetBitWriter Writer(nullptr, 4096);
			bool bSaved = true;
			const bool bSaveReturned = Source.NetSerialize(Writer, nullptr, bSaved);
			FNetBitReader Reader(nullptr, Writer.GetData(), Writer.GetNumBits());
			FNetworkVehicleStates Loaded;
			bool bLoaded = true;
			const bool bLoadReturned = Loaded.NetSerialize(Reader, nullptr, bLoaded);
			LogValue(TEXT("Bits"), static_cast<double>(Writer.GetNumBits()));
			Check(TEXT("U-SER-07b.1"), bSaveReturned && bLoadReturned && !Writer.IsError() && !Reader.IsError() && Reader.GetBitsLeft() == 0,
				FString::Printf(TEXT("the state was written in %lld bits and read back with %lld bits left over and no archive error (all bits read expected)"), Writer.GetNumBits(), Reader.GetBitsLeft()));
			Check(TEXT("U-SER-07b.2"), Loaded.ServerFrame == Source.ServerFrame && Loaded.StateLastVelocity == Source.StateLastVelocity && Loaded.EngineOmega == Source.EngineOmega,
				FString::Printf(TEXT("the state read back is of server frame %d with engine speed %.2f and last velocity %s (%d, %.2f and %s written)"),
					Loaded.ServerFrame, Loaded.EngineOmega, *Loaded.StateLastVelocity.ToString(), Source.ServerFrame, Source.EngineOmega, *Source.StateLastVelocity.ToString()));
			Check(TEXT("U-SER-07b.3"), Loaded.WheelsOmega == Source.WheelsOmega && Loaded.WheelsAngularPosition == Source.WheelsAngularPosition && Loaded.SuspensionLastDisplacement == Source.SuspensionLastDisplacement
				&& Loaded.SuspensionLastSpringLength == Source.SuspensionLastSpringLength && Loaded.SuspensionAveragedLength == Source.SuspensionAveragedLength
				&& Loaded.SuspensionAveragedCount == Source.SuspensionAveragedCount && Loaded.SuspensionAveragedNum == Source.SuspensionAveragedNum,
				FString::Printf(TEXT("the state read back has %d wheels and %d averaged lengths, each array equal to what was written (%d wheels and %d lengths written)"),
					Loaded.WheelsOmega.Num(), Loaded.SuspensionAveragedLength.Num(), Source.WheelsOmega.Num(), Source.SuspensionAveragedLength.Num()));
			RecorderHash.Add(static_cast<double>(Writer.GetNumBits()));
		});

		Case(TEXT("U-SER-07c Wheeled vehicle input between two known frames"), [this]()
		{
			const FNetworkVehicleInputs Min = MakeInput(10, 1.0f);
			const FNetworkVehicleInputs Max = MakeInput(20, 2.0f);
			FNetworkVehicleInputs Middle;
			Middle.LocalFrame = 15;
			Middle.InterpolateData(Min, Max);
			const float ExpectedThrottle = 0.5f * (Min.VehicleInputs.ThrottleInput + Max.VehicleInputs.ThrottleInput);
			LogValue(TEXT("MiddleThrottle"), Middle.VehicleInputs.ThrottleInput);
			Check(TEXT("U-SER-07c.1"), FMath::IsNearlyEqual(Middle.VehicleInputs.ThrottleInput, ExpectedThrottle, 1.0e-4f),
				FString::Printf(TEXT("halfway between a throttle of %.3f on frame 10 and %.3f on frame 20 the input holds %.3f (%.3f expected)"), Min.VehicleInputs.ThrottleInput, Max.VehicleInputs.ThrottleInput, Middle.VehicleInputs.ThrottleInput, ExpectedThrottle));
			/** Two inputs of the same frame leave no span to divide by: the newer one is taken. */
			const FNetworkVehicleInputs SameFrame = MakeInput(10, 2.0f);
			FNetworkVehicleInputs Between;
			Between.LocalFrame = 10;
			Between.InterpolateData(Min, SameFrame);
			LogValue(TEXT("ZeroSpanThrottle"), Between.VehicleInputs.ThrottleInput);
			Check(TEXT("U-SER-07c.2"), FMath::IsFinite(Between.VehicleInputs.ThrottleInput) && Between.VehicleInputs.ThrottleInput == SameFrame.VehicleInputs.ThrottleInput,
				FString::Printf(TEXT("between two inputs of the same frame the input holds a throttle of %.3f (the second input's %.3f expected)"), Between.VehicleInputs.ThrottleInput, SameFrame.VehicleInputs.ThrottleInput));
			RecorderHash.Add(Middle.VehicleInputs.ThrottleInput);
		});

		Case(TEXT("U-SER-07d Wheeled vehicle state between two known frames"), [this]()
		{
			const FNetworkVehicleStates Min = MakeState(10, 1.0f);
			const FNetworkVehicleStates Max = MakeState(20, 2.0f);
			FNetworkVehicleStates Middle;
			Middle.LocalFrame = 15;
			Middle.InterpolateData(Min, Max);
			const float ExpectedOmega = 0.5f * (Min.EngineOmega + Max.EngineOmega);
			const float MiddleWheelOmega = Middle.WheelsOmega.Num() > 0 ? Middle.WheelsOmega[0] : 0.0f;
			LogValue(TEXT("MiddleEngineOmega"), Middle.EngineOmega);
			LogValue(TEXT("MiddleWheelOmega"), MiddleWheelOmega);
			Check(TEXT("U-SER-07d.1"), FMath::IsNearlyEqual(Middle.EngineOmega, ExpectedOmega, 1.0e-3f) && FMath::IsNearlyEqual(MiddleWheelOmega, 0.5f * (Min.WheelsOmega[0] + Max.WheelsOmega[0]), 1.0e-3f),
				FString::Printf(TEXT("halfway between an engine speed of %.1f on frame 10 and %.1f on frame 20 the state holds %.1f, and its first wheel turns at %.1f between %.1f and %.1f (%.1f and %.1f expected)"),
					Min.EngineOmega, Max.EngineOmega, Middle.EngineOmega, MiddleWheelOmega, Min.WheelsOmega[0], Max.WheelsOmega[0], ExpectedOmega, 0.5f * (Min.WheelsOmega[0] + Max.WheelsOmega[0])));
			RecorderHash.Add(Middle.EngineOmega);
		});
	});
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
