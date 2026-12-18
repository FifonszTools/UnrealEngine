// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Engine/ReplicatedState.h"
#include "GameFramework/Actor.h"
#include "Iris/Serialization/NetSerializer.h"
#include "Math/Rotator.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Misc/AutomationTest.h"
#include "Net/Core/Serialization/QuantizedVectorSerialization.h"
#include "NetPhysTestSpec.h"
#include "NetPhysUnitIriHarness.h"
#include "Physics/PhysicsReplicationQuantization.h"
#include "RepMovementNetSerializer.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::NetPhysics::Tests::Private::UnitMathQuantization
{
	using namespace UE::NetPhysics::Tests::Private::UnitIri;

	/** The profile the per-step quantization derives for an actor that replicates movement at these levels. */
	static FQuantizationProfile BuildProfile(EVectorQuantization LocationLevel, EVectorQuantization VelocityLevel, ERotatorQuantization RotationLevel)
	{
		AActor* Actor = NewObject<AActor>(GetTransientPackage(), NAME_None, RF_Transient);
		FRepMovement& Movement = Actor->GetReplicatedMovement_Mutable();
		Movement.LocationQuantizationLevel = LocationLevel;
		Movement.VelocityQuantizationLevel = VelocityLevel;
		Movement.RotationQuantizationLevel = RotationLevel;
		const FQuantizationProfile Profile = BuildProfileFromActor(Actor);
		Actor->MarkAsGarbage();
		return Profile;
	}

	/** The per-step snap of a vector on an active grid: the engine's snap is this call with the grid's scale. */
	static FVector SnapPerStep(const FQuantizationAxisGrid& Grid, const FVector& Value)
	{
		return UE::Net::QuantizeVector(Grid.Scale, Value);
	}

	/** The per-step snap of a rotation in 16 bit mode, as Euler angles: each axis through the short form and back. */
	static FRotator SnapPerStep16Bit(const FRotator& Value)
	{
		return FRotator(
			FRotator::DecompressAxisFromShort(FRotator::CompressAxisToShort(Value.Pitch)),
			FRotator::DecompressAxisFromShort(FRotator::CompressAxisToShort(Value.Yaw)),
			FRotator::DecompressAxisFromShort(FRotator::CompressAxisToShort(Value.Roll)));
	}

	/** Movement as a receiver holds it after the full form of the replicated movement serializer. */
	static FRepMovement ThroughWire(FIrisWire& Wire, const FRepMovement& Sent)
	{
		FRepMovement Received;
		RoundTripFull(UE_NET_GET_SERIALIZER(UE::Net::FRepMovementNetSerializer), Wire, Sent, Received);
		return Received;
	}

	static double MaxAbsDifference(const FVector& A, const FVector& B)
	{
		return (A - B).GetAbsMax();
	}

	/** What one vector level measured: the profile's scales and the largest change the wire made to a snapped value. */
	struct FLevelMeasure
	{
		int32 LocationScale = 0;
		int32 LinearVelocityScale = 0;
		int32 AngularVelocityScale = 0;
		double MaxLocationChange = 0.0;
		double MaxLinearVelocityChange = 0.0;
		double MaxAngularVelocityChange = 0.0;
		bool bWireError = false;

		bool HasEveryGrid() const
		{
			return LocationScale != 0 && LinearVelocityScale != 0 && AngularVelocityScale != 0;
		}

		bool SurvivesUnchanged() const
		{
			return HasEveryGrid() && !bWireError && MaxLocationChange == 0.0 && MaxLinearVelocityChange == 0.0 && MaxAngularVelocityChange == 0.0;
		}
	};

	/** Snaps a fixed set of off-grid values per step at Level and sends each through the wire at the same level. */
	static FLevelMeasure MeasureLevel(FIrisWire& Wire, EVectorQuantization Level)
	{
		const FVector RawValues[] = {
			FVector(1234.56789, -987.654321, 0.333333),
			FVector(-45.6789, 0.0049, 300.125001),
			FVector(12.3456, -0.9876, 720.4321),
			FVector(250000.777, -123456.111, 99999.999),
			FVector(0.01, 0.1, -0.07),
		};
		const int32 NumValues = UE_ARRAY_COUNT(RawValues);

		const FQuantizationProfile Profile = BuildProfile(Level, Level, ERotatorQuantization::ByteComponents);
		FLevelMeasure Measure;
		Measure.LocationScale = Profile.Location.Scale;
		Measure.LinearVelocityScale = Profile.LinearVelocity.Scale;
		Measure.AngularVelocityScale = Profile.AngularVelocity.Scale;
		if (!Measure.HasEveryGrid())
		{
			return Measure;
		}

		for (int32 Index = 0; Index < NumValues; ++Index)
		{
			FRepMovement Sent;
			Sent.LocationQuantizationLevel = Level;
			Sent.VelocityQuantizationLevel = Level;
			Sent.bRepPhysics = true;
			Sent.Location = SnapPerStep(Profile.Location, RawValues[Index]);
			Sent.LinearVelocity = SnapPerStep(Profile.LinearVelocity, RawValues[(Index + 1) % NumValues]);
			Sent.AngularVelocity = SnapPerStep(Profile.AngularVelocity, RawValues[(Index + 2) % NumValues]);
			const FRepMovement Received = ThroughWire(Wire, Sent);
			Measure.bWireError |= Wire.HasError();
			Measure.MaxLocationChange = FMath::Max(Measure.MaxLocationChange, MaxAbsDifference(Sent.Location, Received.Location));
			Measure.MaxLinearVelocityChange = FMath::Max(Measure.MaxLinearVelocityChange, MaxAbsDifference(Sent.LinearVelocity, Received.LinearVelocity));
			Measure.MaxAngularVelocityChange = FMath::Max(Measure.MaxAngularVelocityChange, MaxAbsDifference(Sent.AngularVelocity, Received.AngularVelocity));
		}
		return Measure;
	}
}

/** Unit.Math, quantization: the grid a body is snapped to each physics step against the grid its replicated movement has on the Iris wire. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitMathQuantizationSpec, "Unit.Math", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
END_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitMathQuantizationSpec)

void FNetPhysUnitMathQuantizationSpec::Define()
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitMathQuantization;

	Case(TEXT("U-MAT-08 Per-step quantization grid equals the Iris wire grid"), [this]()
	{
		FIrisWire Wire;

		const FLevelMeasure TwoDecimals = MeasureLevel(Wire, EVectorQuantization::RoundTwoDecimals);
		LogValue(TEXT("TwoDecimalsLocationScale"), TwoDecimals.LocationScale);
		LogValue(TEXT("TwoDecimalsVelocityScale"), TwoDecimals.LinearVelocityScale);
		Check(TEXT("U-MAT-08.1"), TwoDecimals.SurvivesUnchanged(), FString::Printf(TEXT("at RoundTwoDecimals a value snapped per step is unchanged by the wire: scales %d, %d, %d; largest change location %.9g, linear velocity %.9g, angular velocity %.9g; wire error %d"),
			TwoDecimals.LocationScale, TwoDecimals.LinearVelocityScale, TwoDecimals.AngularVelocityScale, TwoDecimals.MaxLocationChange, TwoDecimals.MaxLinearVelocityChange, TwoDecimals.MaxAngularVelocityChange, TwoDecimals.bWireError ? 1 : 0));

		const FLevelMeasure OneDecimal = MeasureLevel(Wire, EVectorQuantization::RoundOneDecimal);
		LogValue(TEXT("OneDecimalLocationScale"), OneDecimal.LocationScale);
		LogValue(TEXT("OneDecimalVelocityScale"), OneDecimal.LinearVelocityScale);
		Check(TEXT("U-MAT-08.2"), OneDecimal.SurvivesUnchanged(), FString::Printf(TEXT("at RoundOneDecimal a value snapped per step is unchanged by the wire: scales %d, %d, %d; largest change location %.9g, linear velocity %.9g, angular velocity %.9g; wire error %d"),
			OneDecimal.LocationScale, OneDecimal.LinearVelocityScale, OneDecimal.AngularVelocityScale, OneDecimal.MaxLocationChange, OneDecimal.MaxLinearVelocityChange, OneDecimal.MaxAngularVelocityChange, OneDecimal.bWireError ? 1 : 0));

		{
			FRepMovement Sent;
			Sent.LocationQuantizationLevel = EVectorQuantization::RoundTwoDecimals;
			Sent.VelocityQuantizationLevel = EVectorQuantization::RoundOneDecimal;
			Sent.Location = FVector(0.01, 0.0, 0.0);
			Sent.LinearVelocity = FVector(0.1, 0.0, 0.0);
			const FRepMovement Received = ThroughWire(Wire, Sent);
			const bool bPowersOfTwo = FMath::IsPowerOfTwo(TwoDecimals.LocationScale) && FMath::IsPowerOfTwo(OneDecimal.LocationScale) && TwoDecimals.LocationScale != 100 && OneDecimal.LocationScale != 10;
			Check(TEXT("U-MAT-08.3"), bPowersOfTwo && Received.Location.X != 0.01 && Received.LinearVelocity.X != 0.1, FString::Printf(TEXT("the grid of a level is a power of two, not the decimal in its name: scales %d and %d; 0.01 at two decimals arrives as %.9g and 0.1 at one decimal as %.9g"), TwoDecimals.LocationScale, OneDecimal.LocationScale, Received.Location.X, Received.LinearVelocity.X));
		}

		{
			/** Char.: the whole-number level has no per-step grid, so a body at the engine's default level is not snapped. */
			const FLevelMeasure WholeNumber = MeasureLevel(Wire, EVectorQuantization::RoundWholeNumber);
			Check(TEXT("U-MAT-08.4"), WholeNumber.LocationScale == 0 && WholeNumber.LinearVelocityScale == 0 && WholeNumber.AngularVelocityScale == 0, FString::Printf(TEXT("at RoundWholeNumber the profile has no grid: scales %d, %d, %d"), WholeNumber.LocationScale, WholeNumber.LinearVelocityScale, WholeNumber.AngularVelocityScale));
		}

		{
			const FQuantizationProfile ShortProfile = BuildProfile(EVectorQuantization::RoundWholeNumber, EVectorQuantization::RoundWholeNumber, ERotatorQuantization::ShortComponents);
			const FRotator RawRotations[] = { FRotator(12.3456, -45.6789, 170.0001), FRotator(-89.5, 359.9999, 0.0027), FRotator(0.0, 90.0, -180.0), FRotator(33.3333, 123.4567, -77.7777) };
			double MaxChange = 0.0;
			bool bWireError = false;
			for (const FRotator& RawRotation : RawRotations)
			{
				FRepMovement Sent;
				Sent.RotationQuantizationLevel = ERotatorQuantization::ShortComponents;
				Sent.Rotation = SnapPerStep16Bit(RawRotation);
				const FRepMovement Received = ThroughWire(Wire, Sent);
				bWireError |= Wire.HasError();
				MaxChange = FMath::Max3(MaxChange, FMath::Abs(Sent.Rotation.Pitch - Received.Rotation.Pitch), FMath::Max(FMath::Abs(Sent.Rotation.Yaw - Received.Rotation.Yaw), FMath::Abs(Sent.Rotation.Roll - Received.Rotation.Roll)));
			}
			Check(TEXT("U-MAT-08.5"), ShortProfile.RotationMode == FQuantizationProfile::ERotationMode::Euler16Bit && MaxChange == 0.0 && !bWireError, FString::Printf(TEXT("at ShortComponents the per-step rotation grid is 16 bits per axis and a rotation on it is unchanged by the wire: mode %d (expected %d), largest change %.9g degrees, wire error %d"),
				static_cast<int32>(ShortProfile.RotationMode), static_cast<int32>(FQuantizationProfile::ERotationMode::Euler16Bit), MaxChange, bWireError ? 1 : 0));

			/** Char.: the byte level has no per-step rotation grid, so a body at the engine's default rotation level is not snapped. */
			const FQuantizationProfile ByteProfile = BuildProfile(EVectorQuantization::RoundWholeNumber, EVectorQuantization::RoundWholeNumber, ERotatorQuantization::ByteComponents);
			Check(TEXT("U-MAT-08.6"), ByteProfile.RotationMode == FQuantizationProfile::ERotationMode::None, FString::Printf(TEXT("at ByteComponents the profile has no rotation grid: mode %d"), static_cast<int32>(ByteProfile.RotationMode)));
		}
	});
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
