// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Cadence/CadenceVisualDebugger.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_CHAOS_VISUAL_DEBUGGER

#include "Cadence/CadenceInputSubsystem.h"
#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "Cadence/CadenceVisualDebuggerPrivate.h"
#include "Chaos/Box.h"
#include "Chaos/ImplicitObject.h"
#include "Chaos/ImplicitObjectType.h"
#include "ChaosVisualDebugger/ChaosVDParticleExtraData.h"
#include "ChaosVisualDebugger/ChaosVisualDebuggerTrace.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "GameFramework/PlayerState.h"
#include "InputAction.h"
#include "InputActionValue.h"
#include "InputTriggers.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Templates/Tuple.h"
#include "UObject/Class.h"
#include "UObject/EnumProperty.h"
#include "UObject/GCObjectScopeGuard.h"
#include "UObject/Package.h"
#include "UObject/PropertyOptional.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/WeakObjectPtr.h"

namespace UE::Cadence::VD::Test
{
	static FCadenceVDInputRaise MakeRecordRaise(const FString& ActionName, uint64 RecordedFrame)
	{
		FCadenceVDInputRaise Raise;
		Raise.ActionName = ActionName;
		Raise.Value = FVector(1.0, 0.0, 0.0);
		Raise.TriggerEvent = ETriggerEvent::Triggered;
		Raise.Role = ECadenceVDInputRole::ClientLocal;
		Raise.RecordedFrame = RecordedFrame;
		return Raise;
	}

	/** The frame info of a game-thread frame with the given stamp, as the frame scope makes it. */
	static FCadenceVDFrameInfo MakeFrameInfo(int64 EncodedStamp, uint64 CadenceFrameNumber, uint8 ResimKind)
	{
		FCadenceVDFrameInfo FrameInfo;
		FrameInfo.SetStamp(EncodedStamp);
		FrameInfo.CadenceFrameNumber = CadenceFrameNumber;
		FrameInfo.ResimKind = ResimKind;
		return FrameInfo;
	}

	static FCadenceVDInputFrame MakeInputFrame(int64 EncodedStamp, uint64 CadenceFrameNumber, uint8 ResimKind, int32 NumRaises)
	{
		FCadenceVDInputFrame Frame = Private::MakeInputFrameFields(MakeFrameInfo(EncodedStamp, CadenceFrameNumber, ResimKind));
		Frame.PlayerId = 256;
		Frame.EntityName = TEXT("CadenceVDTestEntity");
		for (int32 RaiseIndex = 0; RaiseIndex < NumRaises; ++RaiseIndex)
		{
			Frame.Raises.Add(MakeRecordRaise(TEXT("IA_CadenceVDTestMove"), CadenceFrameNumber + RaiseIndex));
		}
		return Frame;
	}

	/** A record's bytes read back the way the viewer reads them, through the CVD name table. */
	template<typename RecordType>
	static bool DecodeRecord(const TArray<uint8>& Bytes, RecordType& OutRecord)
	{
		Chaos::VisualDebugger::FChaosVDExtraDataStructEntry Entry;
		Entry.Bytes = Bytes;
		return Entry.ReadInto(*RecordType::StaticStruct(), &OutRecord, FChaosVisualDebuggerTrace::GetNameTableInstance());
	}

	static bool DecodeInputFrame(const Chaos::VisualDebugger::FChaosVDExtraDataStructEntry& Entry, FCadenceVDInputFrame& OutFrame)
	{
		return Entry.ReadInto(*FCadenceVDInputFrame::StaticStruct(), &OutFrame, FChaosVisualDebuggerTrace::GetNameTableInstance());
	}

	/**
	 * Five <predicts> var properties of the kinds a var source captures (int64, double, bool, enum, and a second int64 whose name is mangled as
	 * Verse mangles it), on a transient struct that only owns them, in that order. The enum is mangled too, and so is its enumerator 2. Held
	 * strongly, so the properties live as long as the layout.
	 */
	struct FPredictsVarsTestLayout
	{
		FPredictsVarsTestLayout()
		{
			Owner.Reset(NewObject<UScriptStruct>(GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), UScriptStruct::StaticClass(), TEXT("CadenceVDPredictsVarsTestStruct")), RF_Transient));
			Enum.Reset(NewObject<UEnum>(GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), UEnum::StaticClass(), TEXT("__verse_0x9ABCDEF0_CadenceVDPredictsVarsTestEnum")), RF_Transient));
			const FString EnumName = Enum->GetName();
			TArray<TPair<FName, int64>> Enumerators = {
				{ FName(*(EnumName + TEXT("::Idle"))), 0 },
				{ FName(*(EnumName + TEXT("::Charging"))), 1 },
				{ FName(*(EnumName + TEXT("::__verse_0xABCDEF01_Running"))), 2 },
			};
			Enum->SetEnums(Enumerators, UEnum::ECppForm::EnumClass, UEnum::EUnderlyingType::uint8, EEnumFlags::None, UEnum::EAddMaxKeyIfMissing::No);

			FEnumProperty* ModeProperty = new FEnumProperty(Owner.Get(), TEXT("Mode"));
			ModeProperty->AddCppProperty(new FByteProperty(ModeProperty, TEXT("UnderlyingType")));
			ModeProperty->SetEnum(Enum.Get());

			Owner->AddCppProperty(new FInt64Property(Owner.Get(), TEXT("Count")));
			Owner->AddCppProperty(new FDoubleProperty(Owner.Get(), TEXT("PathTime")));
			Owner->AddCppProperty(new FBoolProperty(Owner.Get(), TEXT("bActive")));
			Owner->AddCppProperty(ModeProperty);
			Owner->AddCppProperty(new FInt64Property(Owner.Get(), TEXT("__verse_0x12345678_Speed")));
			Owner->StaticLink(true);

			Properties = { Owner->FindPropertyByName(TEXT("Count")), Owner->FindPropertyByName(TEXT("PathTime")), Owner->FindPropertyByName(TEXT("bActive")), Owner->FindPropertyByName(TEXT("Mode")),
				Owner->FindPropertyByName(TEXT("__verse_0x12345678_Speed")) };
		}

		TStrongObjectPtr<UScriptStruct> Owner;
		TStrongObjectPtr<UEnum> Enum;
		TArray<const FProperty*> Properties;
	};

	template<typename ValueType>
	static void AppendValue(TArray<uint8>& Blob, ValueType Value)
	{
		Blob.Append(reinterpret_cast<const uint8*>(&Value), sizeof(ValueType));
	}

	/** A capture of the layout's vars, written the way FCadencePredictsVarStateSource does: each value back to back, a bool as one byte, the others at their property's size. */
	static TArray<uint8> MakePredictsVarsBlob(int64 Count, double PathTime, bool bActive, uint8 Mode, int64 Speed = 0)
	{
		TArray<uint8> Blob;
		AppendValue<int64>(Blob, Count);
		AppendValue<double>(Blob, PathTime);
		AppendValue<uint8>(Blob, bActive ? 1 : 0);
		AppendValue<uint8>(Blob, Mode);
		AppendValue<int64>(Blob, Speed);
		return Blob;
	}

	/**
	 * An object-reference <predicts> var followed by an int one, on a transient struct that only owns them, in that order: where the int is read
	 * from shows how many bytes the reference before it takes in a capture. Held strongly, so the properties live as long as the layout.
	 */
	struct FPredictsObjectVarTestLayout
	{
		FPredictsObjectVarTestLayout()
		{
			Owner.Reset(NewObject<UScriptStruct>(GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), UScriptStruct::StaticClass(), TEXT("CadenceVDPredictsObjectVarTestStruct")), RF_Transient));

			FObjectProperty* TargetProperty = new FObjectProperty(Owner.Get(), TEXT("__verse_0x12345678_Target"));
			TargetProperty->SetPropertyClass(UInputAction::StaticClass());
			Owner->AddCppProperty(TargetProperty);
			Owner->AddCppProperty(new FInt64Property(Owner.Get(), TEXT("Count")));
			Owner->StaticLink(true);

			Properties = { Owner->FindPropertyByName(TEXT("__verse_0x12345678_Target")), Owner->FindPropertyByName(TEXT("Count")) };
		}

		TStrongObjectPtr<UScriptStruct> Owner;
		TArray<const FProperty*> Properties;
	};

	/** A capture of the object-var layout, written the way FCadencePredictsVarStateSource does: the reference as an FWeakObjectPtr, then the int. */
	static TArray<uint8> MakePredictsObjectVarBlob(const UObject* Target, int64 Count)
	{
		TArray<uint8> Blob;
		AppendValue<FWeakObjectPtr>(Blob, FWeakObjectPtr(Target));
		AppendValue<int64>(Blob, Count);
		return Blob;
	}

	/**
	 * Five option <predicts> vars (of an int, of a logic, of an object reference, of a float and of an enum) followed by an int one, on a transient
	 * struct that only owns them, in that order: where each is read from shows how many bytes the options before it take in a capture. Held
	 * strongly, so the properties live as long as the layout.
	 */
	struct FPredictsOptionalVarTestLayout
	{
		FPredictsOptionalVarTestLayout()
		{
			Owner.Reset(NewObject<UScriptStruct>(GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), UScriptStruct::StaticClass(), TEXT("CadenceVDPredictsOptionalVarTestStruct")), RF_Transient));

			Enum.Reset(NewObject<UEnum>(GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), UEnum::StaticClass(), TEXT("CadenceVDPredictsOptionalVarTestEnum")), RF_Transient));
			const FString EnumName = Enum->GetName();
			TArray<TPair<FName, int64>> Enumerators = {
				{ FName(*(EnumName + TEXT("::Idle"))), 0 },
				{ FName(*(EnumName + TEXT("::Charging"))), 1 },
			};
			Enum->SetEnums(Enumerators, UEnum::ECppForm::EnumClass, UEnum::EUnderlyingType::uint8, EEnumFlags::None, UEnum::EAddMaxKeyIfMissing::No);

			FOptionalProperty* AmountProperty = new FOptionalProperty(Owner.Get(), TEXT("__verse_0x12345678_Amount"));
			AmountProperty->AddCppProperty(new FInt64Property(AmountProperty, TEXT("Value")));

			FOptionalProperty* ArmedProperty = new FOptionalProperty(Owner.Get(), TEXT("Armed"));
			ArmedProperty->AddCppProperty(new FBoolProperty(ArmedProperty, TEXT("Value")));

			FOptionalProperty* TargetProperty = new FOptionalProperty(Owner.Get(), TEXT("Target"));
			FObjectProperty* TargetValueProperty = new FObjectProperty(TargetProperty, TEXT("Value"));
			TargetValueProperty->SetPropertyClass(UInputAction::StaticClass());
			TargetProperty->AddCppProperty(TargetValueProperty);

			FOptionalProperty* RatioProperty = new FOptionalProperty(Owner.Get(), TEXT("Ratio"));
			RatioProperty->AddCppProperty(new FDoubleProperty(RatioProperty, TEXT("Value")));

			FOptionalProperty* ModeProperty = new FOptionalProperty(Owner.Get(), TEXT("Mode"));
			FEnumProperty* ModeValueProperty = new FEnumProperty(ModeProperty, TEXT("Value"));
			ModeValueProperty->AddCppProperty(new FByteProperty(ModeValueProperty, TEXT("UnderlyingType")));
			ModeValueProperty->SetEnum(Enum.Get());
			ModeProperty->AddCppProperty(ModeValueProperty);

			Owner->AddCppProperty(AmountProperty);
			Owner->AddCppProperty(ArmedProperty);
			Owner->AddCppProperty(TargetProperty);
			Owner->AddCppProperty(RatioProperty);
			Owner->AddCppProperty(ModeProperty);
			Owner->AddCppProperty(new FInt64Property(Owner.Get(), TEXT("Count")));
			Owner->StaticLink(true);

			Properties = { Owner->FindPropertyByName(TEXT("__verse_0x12345678_Amount")), Owner->FindPropertyByName(TEXT("Armed")), Owner->FindPropertyByName(TEXT("Target")),
				Owner->FindPropertyByName(TEXT("Ratio")), Owner->FindPropertyByName(TEXT("Mode")), Owner->FindPropertyByName(TEXT("Count")) };
		}

		/** The property of the value the option var at VarIndex holds. */
		template<typename ValuePropertyType>
		const ValuePropertyType* GetOptionValueProperty(int32 VarIndex) const
		{
			return CastField<ValuePropertyType>(CastField<FOptionalProperty>(Properties[VarIndex])->GetValueProperty());
		}

		TStrongObjectPtr<UScriptStruct> Owner;
		TStrongObjectPtr<UEnum> Enum;
		TArray<const FProperty*> Properties;
	};

	/**
	 * A capture of the option-var layout, written the way FCadencePredictsVarStateSource does: each option as a set byte and then its value's
	 * capture, zeroed when the option is unset, then the int.
	 */
	static TArray<uint8> MakePredictsOptionalVarBlob(TOptional<int64> Amount, TOptional<bool> Armed, TOptional<const UObject*> Target, TOptional<double> Ratio, TOptional<uint8> Mode, int64 Count)
	{
		TArray<uint8> Blob;
		AppendValue<uint8>(Blob, Amount.IsSet() ? 1 : 0);
		AppendValue<int64>(Blob, Amount.Get(0));
		AppendValue<uint8>(Blob, Armed.IsSet() ? 1 : 0);
		AppendValue<uint8>(Blob, Armed.Get(false) ? 1 : 0);
		AppendValue<uint8>(Blob, Target.IsSet() ? 1 : 0);
		if (Target.IsSet())
		{
			AppendValue<FWeakObjectPtr>(Blob, FWeakObjectPtr(Target.GetValue()));
		}
		else
		{
			Blob.AddZeroed(sizeof(FWeakObjectPtr));
		}
		AppendValue<uint8>(Blob, Ratio.IsSet() ? 1 : 0);
		AppendValue<double>(Blob, Ratio.Get(0.0));
		AppendValue<uint8>(Blob, Mode.IsSet() ? 1 : 0);
		AppendValue<uint8>(Blob, Mode.Get(0));
		AppendValue<int64>(Blob, Count);
		return Blob;
	}

	/**
	 * Two <predicts> vars that are options of options (an option of an option of an int, and an int inside DeepDepth options) followed by an int
	 * one, on a transient struct that only owns them, in that order. Held strongly, so the properties live as long as the layout.
	 */
	struct FPredictsNestedOptionalVarTestLayout
	{
		static constexpr int32 NestedDepth = 2;
		static constexpr int32 DeepDepth = 12;

		FPredictsNestedOptionalVarTestLayout()
		{
			Owner.Reset(NewObject<UScriptStruct>(GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), UScriptStruct::StaticClass(), TEXT("CadenceVDPredictsNestedOptionalVarTestStruct")), RF_Transient));

			Owner->AddCppProperty(MakeNestedOption(TEXT("Nested"), NestedDepth));
			Owner->AddCppProperty(MakeNestedOption(TEXT("Deep"), DeepDepth));
			Owner->AddCppProperty(new FInt64Property(Owner.Get(), TEXT("Count")));
			Owner->StaticLink(true);

			Properties = { Owner->FindPropertyByName(TEXT("Nested")), Owner->FindPropertyByName(TEXT("Deep")), Owner->FindPropertyByName(TEXT("Count")) };
		}

		TStrongObjectPtr<UScriptStruct> Owner;
		TArray<const FProperty*> Properties;

	private:
		/** An option property of Owner named Name: Depth options, one inside the other, around an int. */
		FOptionalProperty* MakeNestedOption(const TCHAR* Name, int32 Depth) const
		{
			TArray<FOptionalProperty*> Options;
			Options.Add(new FOptionalProperty(Owner.Get(), Name));
			for (int32 Level = 1; Level < Depth; ++Level)
			{
				Options.Add(new FOptionalProperty(Options.Last(), TEXT("Value")));
			}

			/** Each option is given its value once that value is whole, the innermost first. */
			Options.Last()->AddCppProperty(new FInt64Property(Options.Last(), TEXT("Value")));
			for (int32 Level = Depth - 1; Level > 0; --Level)
			{
				Options[Level - 1]->AddCppProperty(Options[Level]);
			}
			return Options[0];
		}
	};

	/**
	 * Appends a capture of an int inside Depth options, written the way FCadencePredictsVarStateSource does: the outer NumSet options set, the
	 * int Value when all of them are, and what an unset option holds zeroed.
	 */
	static void AppendNestedOptionCapture(TArray<uint8>& Blob, int32 Depth, int32 NumSet, int64 Value)
	{
		for (int32 Level = 0; Level < NumSet; ++Level)
		{
			AppendValue<uint8>(Blob, 1);
		}

		if (NumSet == Depth)
		{
			AppendValue<int64>(Blob, Value);
		}
		else
		{
			Blob.AddZeroed(Depth - NumSet + static_cast<int32>(sizeof(int64)));
		}
	}

	/** A source that names a fixed set of related objects, as an entity source names its entity and components. It moves no body, so it has no particle of its own. */
	class FRelatedObjectsTestSource final : public ICadenceStateSource
	{
	public:
		explicit FRelatedObjectsTestSource(TArray<const UObject*> InRelatedObjects)
			: RelatedObjects(MoveTemp(InRelatedObjects))
		{
		}

		virtual bool ReadState_GameThread(FCadenceBodyState& OutState) const override
		{
			return false;
		}

		virtual bool RestoreState_GameThread(const FCadenceBodyState& State) override
		{
			return false;
		}

		virtual bool IsValid_GameThread() const override
		{
			return true;
		}

		virtual void ForEachRelatedObjectForVD(TFunctionRef<void(const UObject&)> Visit) const override
		{
			for (const UObject* RelatedObject : RelatedObjects)
			{
				Visit(*RelatedObject);
			}
		}

	private:
		TArray<const UObject*> RelatedObjects;
	};

	/** A source with a driving player that does, or does not, record inputs, as an entity source and a predicts-var source of the same possessed entity do. */
	class FInputsTestSource final : public ICadenceStateSource
	{
	public:
		FInputsTestSource(const APlayerState* InPlayer, bool bInRecordsInputs)
			: Player(InPlayer)
			, bRecordsInputs(bInRecordsInputs)
		{
		}

		virtual bool ReadState_GameThread(FCadenceBodyState& OutState) const override
		{
			return false;
		}

		virtual bool RestoreState_GameThread(const FCadenceBodyState& State) override
		{
			return false;
		}

		virtual bool IsValid_GameThread() const override
		{
			return true;
		}

		virtual const APlayerState* GetDrivingPlayer_GameThread() const override
		{
			return Player;
		}

		virtual bool RecordsInputsForVD() const override
		{
			return bRecordsInputs;
		}

	private:
		const APlayerState* Player = nullptr;
		bool bRecordsInputs = true;
	};

	static FCadenceVDPredictsVarsFrame MakePredictsVarsFrame(int64 EncodedStamp, uint64 CadenceFrameNumber, uint8 ResimKind, int32 NumVars)
	{
		FCadenceVDPredictsVarsFrame Frame = Private::MakePredictsVarsFrameFields(MakeFrameInfo(EncodedStamp, CadenceFrameNumber, ResimKind));
		Frame.ObjectName = TEXT("CadenceVDTestObject");
		Frame.bFromStateCache = true;
		for (int32 VarIndex = 0; VarIndex < NumVars; ++VarIndex)
		{
			FCadenceVDPredictsVar& Var = Frame.Vars.AddDefaulted_GetRef();
			Var.Name = TEXT("PathTime");
			Var.Kind = ECadenceVDPredictsVarKind::Float;
			Var.Type = TEXT("float");
			Var.FloatValue = 0.5 * static_cast<double>(VarIndex);
			Var.Value = FString::SanitizeFloat(Var.FloatValue);
		}
		return Frame;
	}

	/** A <predicts> vars source of part of another tracked object (a component of an entity), naming that object as GetRecordsOwnerObjectForVD. */
	class FOwnedVarsTestSource final : public ICadenceStateSource
	{
	public:
		explicit FOwnedVarsTestSource(const UObject* InOwnerObject)
			: OwnerObject(InOwnerObject)
		{
		}

		virtual bool ReadState_GameThread(FCadenceBodyState& OutState) const override
		{
			return false;
		}

		virtual bool RestoreState_GameThread(const FCadenceBodyState& State) override
		{
			return false;
		}

		virtual bool IsValid_GameThread() const override
		{
			return true;
		}

		virtual bool RecordsInputsForVD() const override
		{
			return false;
		}

		virtual const UObject* GetRecordsOwnerObjectForVD() const override
		{
			return OwnerObject;
		}

	private:
		const UObject* OwnerObject = nullptr;
	};

	/** Where a frame's records are filed, as EndGameThreadFrameRecords files them: the physics-keyed ones pending a flush, and the closing game-thread frame's. */
	struct FTestRecordTargets
	{
		Private::FAccumulator Pending;
		Private::FAccumulator GameThreadFrame;
		Private::FRecordTargets Targets{ Pending, GameThreadFrame };
	};

	/** Files InputFrame under a physics particle only, as for a source with no game-thread particle. */
	static void AccumulatePhysicsInputFrame(Private::FAccumulator& Accumulator, int32 ParticleId, FCadenceVDInputFrame&& InputFrame, FCadenceVDStats& Stats)
	{
		Private::FAccumulator GameThreadFrame;
		Private::FRecordTargets Targets{ Accumulator, GameThreadFrame };
		Private::AccumulateInputFrame(Targets, Private::FRecordParticleIds{ ParticleId, INDEX_NONE }, MoveTemp(InputFrame), Stats);
	}

	/** Files VarsFrame under a physics particle only, as for a source with no game-thread particle. */
	static void AccumulatePhysicsPredictsVarsFrame(Private::FAccumulator& Accumulator, int32 ParticleId, FCadenceVDPredictsVarsFrame&& VarsFrame, FCadenceVDStats& Stats)
	{
		Private::FAccumulator GameThreadFrame;
		Private::FRecordTargets Targets{ Accumulator, GameThreadFrame };
		Private::AccumulatePredictsVarsFrame(Targets, Private::FRecordParticleIds{ ParticleId, INDEX_NONE }, MoveTemp(VarsFrame), Stats);
	}
}

/** The accumulator and the payload it builds, with no world, recording or viewer. ApplicationContextMask so it also runs in game and commandlet. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDInputAccumulatorTest, "Cadence.Unit.VD.InputAccumulator",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDInputAccumulatorTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD;
	using namespace UE::Cadence::VD::Test;

	constexpr int32 ParticleId = 7;
	const int64 ForwardStamp = UCadenceSubsystem::EncodeStamp(4321, 0.1875);
	const int64 ResimStamp = UCadenceSubsystem::EncodeStamp(4319, 0.5);

	Private::FAccumulator Accumulator;
	FCadenceVDStats Stats;
	AccumulatePhysicsInputFrame(Accumulator, ParticleId, MakeInputFrame(ForwardStamp, 40, FCadenceVDFrameInfo::ResimKindForward, 1), Stats);
	AccumulatePhysicsInputFrame(Accumulator, ParticleId, MakeInputFrame(ResimStamp, 38, FCadenceVDFrameInfo::ResimKindResimFrame, 2), Stats);

	TestEqual(TEXT("two game-thread frames of one particle accumulate under that one particle"), Accumulator.Num(), 1);
	TestEqual(TEXT("and count as two input frames"), Stats.InputFramesEmitted, 2);
	const Private::FAccumulated* Accumulated = Accumulator.Find(ParticleId);
	if (!TestNotNull(TEXT("the particle has an accumulated entry"), Accumulated))
	{
		return false;
	}

	{
		const Chaos::VisualDebugger::FChaosVDParticleExtraData Payload = Private::BuildPayload(*Accumulated);
		if (!TestEqual(TEXT("the payload holds one category"), Payload.Categories.Num(), 1))
		{
			return false;
		}
		const Chaos::VisualDebugger::FChaosVDExtraDataCategory& Category = Payload.Categories[0];
		TestEqual(TEXT("named Cadence Inputs"), Category.CategoryName, FName(TEXT("Cadence Inputs")));
		TestEqual(TEXT("traced through the CadenceInputs channel"), Category.SourceChannelId, FName(TEXT("CadenceInputs")));
		if (!TestEqual(TEXT("with one entry per game-thread frame"), Category.Entries.Num(), 2))
		{
			return false;
		}

		const int64 ExpectedStamps[] = { ForwardStamp, ResimStamp };
		const int64 ExpectedSteps[] = { 4321, 4319 };
		const float ExpectedFractions[] = { 0.1875f, 0.5f };
		const uint64 ExpectedFrameNumbers[] = { 40, 38 };
		const ECadenceVDResimKind ExpectedKinds[] = { ECadenceVDResimKind::Forward, ECadenceVDResimKind::ResimFrame };
		const int32 ExpectedRaises[] = { 1, 2 };
		for (int32 EntryIndex = 0; EntryIndex < Category.Entries.Num(); ++EntryIndex)
		{
			const Chaos::VisualDebugger::FChaosVDExtraDataStructEntry& Entry = Category.Entries[EntryIndex];
			TestEqual(FString::Printf(TEXT("entry %d is an FCadenceVDInputFrame"), EntryIndex), Entry.StructTypePath, FName(*FCadenceVDInputFrame::StaticStruct()->GetPathName()));

			FCadenceVDInputFrame Decoded;
			if (!TestTrue(FString::Printf(TEXT("entry %d reads back whole"), EntryIndex), DecodeInputFrame(Entry, Decoded)))
			{
				continue;
			}
			TestEqual(FString::Printf(TEXT("entry %d keeps its frame's order: stamp"), EntryIndex), Decoded.EncodedStamp, ExpectedStamps[EntryIndex]);
			TestEqual(FString::Printf(TEXT("entry %d: step"), EntryIndex), Decoded.Step, ExpectedSteps[EntryIndex]);
			TestEqual(FString::Printf(TEXT("entry %d: sub-step fraction"), EntryIndex), Decoded.SubStepFraction, ExpectedFractions[EntryIndex], 1.e-6f);
			TestEqual(FString::Printf(TEXT("entry %d: Cadence frame number"), EntryIndex), Decoded.CadenceFrameNumber, ExpectedFrameNumbers[EntryIndex]);
			TestEqual(FString::Printf(TEXT("entry %d: resim kind"), EntryIndex), Decoded.ResimKind, ExpectedKinds[EntryIndex]);
			TestEqual(FString::Printf(TEXT("entry %d: player id"), EntryIndex), Decoded.PlayerId, 256);
			TestEqual(FString::Printf(TEXT("entry %d: entity name"), EntryIndex), Decoded.EntityName, FString(TEXT("CadenceVDTestEntity")));
			if (TestEqual(FString::Printf(TEXT("entry %d: raises"), EntryIndex), Decoded.Raises.Num(), ExpectedRaises[EntryIndex]))
			{
				TestEqual(FString::Printf(TEXT("entry %d: first raise's action"), EntryIndex), Decoded.Raises[0].ActionName, FString(TEXT("IA_CadenceVDTestMove")));
				TestEqual(FString::Printf(TEXT("entry %d: first raise's recorded frame"), EntryIndex), Decoded.Raises[0].RecordedFrame, ExpectedFrameNumbers[EntryIndex]);
			}
		}
	}

	/** An entity without a particle: its raises are counted and never filed, so no payload is ever built for INDEX_NONE. */
	AccumulatePhysicsInputFrame(Accumulator, INDEX_NONE, MakeInputFrame(ForwardStamp, 40, FCadenceVDFrameInfo::ResimKindForward, 3), Stats);
	TestEqual(TEXT("an unmapped frame counts each of its raises as unmapped"), Stats.InputRaisesUnmapped, 3);
	TestEqual(TEXT("and is not an emitted input frame"), Stats.InputFramesEmitted, 2);
	TestFalse(TEXT("and adds no INDEX_NONE particle"), Accumulator.Contains(INDEX_NONE));
	TestEqual(TEXT("and no entry"), Accumulator.FindChecked(ParticleId).InputFrames.Num(), 2);

	TestEqual(TEXT("an empty accumulation builds a payload without categories"), Private::BuildPayload(Private::FAccumulated()).Categories.Num(), 0);
	return true;
}

/** The flush rule EndEngineFrameRecords applies: one payload per particle per physics step, entries kept across engine frames until the step moves. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDInputFlushPerPhysicsFrameTest, "Cadence.Unit.VD.InputFlushPerPhysicsFrame",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDInputFlushPerPhysicsFrameTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD;
	using namespace UE::Cadence::VD::Test;

	constexpr int32 ParticleId = 7;
	TArray<TPair<int32, Private::FAccumulated>> Traced;
	const auto Capture = [&Traced](int32 TracedParticleId, const Private::FAccumulated& Accumulated)
	{
		Traced.Emplace(TracedParticleId, Accumulated);
	};

	/** As after a flush at physics step 5. */
	Private::FPendingRecords Pending;
	Pending.LastFlushPhysicsStep = 5;
	FCadenceVDStats Stats;

	/** Two engine frames inside physics step 5. */
	AccumulatePhysicsInputFrame(Pending.Accumulator, ParticleId, MakeInputFrame(int64(100) << 6, 40, FCadenceVDFrameInfo::ResimKindForward, 1), Stats);
	TestFalse(TEXT("the first engine frame in the same physics step does not flush"), Private::FlushRecords(Pending, 5, Stats, Capture));
	AccumulatePhysicsInputFrame(Pending.Accumulator, ParticleId, MakeInputFrame((int64(100) << 6) | 32, 41, FCadenceVDFrameInfo::ResimKindForward, 2), Stats);
	TestFalse(TEXT("nor does the second"), Private::FlushRecords(Pending, 5, Stats, Capture));
	TestEqual(TEXT("so nothing is traced"), Traced.Num(), 0);
	TestEqual(TEXT("and both count as skipped flushes"), Stats.FlushesSkipped, 2);
	TestEqual(TEXT("and both engine frames' entries are kept"), Pending.Accumulator.FindChecked(ParticleId).InputFrames.Num(), 2);

	/** The next physics step was dispatched. */
	TestTrue(TEXT("a moved physics step flushes"), Private::FlushRecords(Pending, 6, Stats, Capture));
	if (TestEqual(TEXT("one payload"), Traced.Num(), 1))
	{
		TestEqual(TEXT("for the particle"), Traced[0].Key, ParticleId);
		const TArray<FCadenceVDInputFrame>& Frames = Traced[0].Value.InputFrames;
		if (TestEqual(TEXT("holding the entries of both engine frames"), Frames.Num(), 2))
		{
			TestEqual(TEXT("in order: the first"), Frames[0].CadenceFrameNumber, uint64(40));
			TestEqual(TEXT("then the second"), Frames[1].CadenceFrameNumber, uint64(41));
		}
		TestEqual(TEXT("and its payload holds both entries"), Private::BuildPayload(Traced[0].Value).Categories[0].Entries.Num(), 2);
	}
	TestEqual(TEXT("counted as traced"), Stats.PayloadsTraced, 1);
	TestTrue(TEXT("the flush clears the pending entries"), Pending.Accumulator.IsEmpty());
	TestEqual(TEXT("and remembers the step it flushed at"), Pending.LastFlushPhysicsStep, 6);
	TestFalse(TEXT("with nothing pending a moved step does nothing"), Private::FlushRecords(Pending, 7, Stats, Capture));
	TestEqual(TEXT("and counts no skipped flush"), Stats.FlushesSkipped, 2);
	TestEqual(TEXT("nor leaves its step behind"), Pending.LastFlushPhysicsStep, 6);

	/** Physics stalled at step 6: entries pile up past the viewer's limit, and still no second payload is traced for the step. */
	Traced.Reset();
	constexpr int32 OtherParticleId = 8;
	for (int32 FrameIndex = 0; FrameIndex < MaxEntriesPerCategory + 2; ++FrameIndex)
	{
		AccumulatePhysicsInputFrame(Pending.Accumulator, ParticleId, MakeInputFrame(int64(101) << 6, 42 + FrameIndex, FCadenceVDFrameInfo::ResimKindForward, 0), Stats);
	}
	AccumulatePhysicsInputFrame(Pending.Accumulator, OtherParticleId, MakeInputFrame(int64(101) << 6, 42, FCadenceVDFrameInfo::ResimKindForward, 0), Stats);
	TestFalse(TEXT("over the limit the stalled step still does not flush"), Private::FlushRecords(Pending, 6, Stats, Capture));
	TestEqual(TEXT("and traces nothing"), Traced.Num(), 0);
	TestEqual(TEXT("counted as skipped"), Stats.FlushesSkipped, 3);
	TestEqual(TEXT("the two oldest entries are cut"), Stats.RecordEntriesDropped, 2);
	const TArray<FCadenceVDInputFrame>& Kept = Pending.Accumulator.FindChecked(ParticleId).InputFrames;
	if (TestEqual(TEXT("leaving the limit's worth"), Kept.Num(), MaxEntriesPerCategory))
	{
		TestEqual(TEXT("the newest, in order"), Kept[0].CadenceFrameNumber, uint64(44));
		TestEqual(TEXT("to the last accumulated"), Kept.Last().CadenceFrameNumber, uint64(42 + MaxEntriesPerCategory + 1));
	}
	TestEqual(TEXT("the other particle keeps its one entry"), Pending.Accumulator.FindChecked(OtherParticleId).InputFrames.Num(), 1);

	/** The step moves: one payload per particle, the cut one holding the limit's worth. */
	TestTrue(TEXT("the moved step flushes"), Private::FlushRecords(Pending, 7, Stats, Capture));
	TestEqual(TEXT("one payload per particle"), Traced.Num(), 2);
	TestEqual(TEXT("cutting nothing more"), Stats.RecordEntriesDropped, 2);
	for (const TPair<int32, Private::FAccumulated>& Payload : Traced)
	{
		TestEqual(TEXT("holding what was kept"), Payload.Value.InputFrames.Num(), Payload.Key == ParticleId ? MaxEntriesPerCategory : 1);
	}
	TestTrue(TEXT("and the flush clears them"), Pending.Accumulator.IsEmpty());
	return true;
}

/** Verse's name mangling is removed only in its exact form: "__verse_0x", eight hex digits, an underscore. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDDemangleVerseNameTest, "Cadence.Unit.VD.DemangleVerseName",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDDemangleVerseNameTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD;

	TestEqual(TEXT("a mangled name reads without its prefix"), Private::DemangleVerseName(FName(TEXT("__verse_0x88A2282F_VelX"))), FString(TEXT("VelX")));
	TestEqual(TEXT("lower case hex digits count"), Private::DemangleVerseName(FName(TEXT("__verse_0xabcdef01_Speed"))), FString(TEXT("Speed")));
	TestEqual(TEXT("only the prefix goes: an underscore in the name stays"), Private::DemangleVerseName(FName(TEXT("__verse_0x12345678_Move_Speed"))), FString(TEXT("Move_Speed")));
	TestEqual(TEXT("a plain name is unchanged"), Private::DemangleVerseName(FName(TEXT("IA_Press"))), FString(TEXT("IA_Press")));
	TestEqual(TEXT("None is unchanged"), Private::DemangleVerseName(FName(NAME_None)), FString(TEXT("None")));
	TestEqual(TEXT("seven digits is unchanged"), Private::DemangleVerseName(FName(TEXT("__verse_0x1234567_VelX"))), FString(TEXT("__verse_0x1234567_VelX")));
	TestEqual(TEXT("nine digits is unchanged"), Private::DemangleVerseName(FName(TEXT("__verse_0x123456789_VelX"))), FString(TEXT("__verse_0x123456789_VelX")));
	TestEqual(TEXT("non-hex digits are unchanged"), Private::DemangleVerseName(FName(TEXT("__verse_0x1234567G_VelX"))), FString(TEXT("__verse_0x1234567G_VelX")));
	TestEqual(TEXT("a prefix with no underscore after the digits is unchanged"), Private::DemangleVerseName(FName(TEXT("__verse_0x12345678"))), FString(TEXT("__verse_0x12345678")));
	TestEqual(TEXT("the prefix in the middle of a name is unchanged"), Private::DemangleVerseName(FName(TEXT("A__verse_0x12345678_VelX"))), FString(TEXT("A__verse_0x12345678_VelX")));
	return true;
}

/** The decode of a <predicts> var capture: the four kinds, in the var list's order, with the offsets rebuilt by the captured-size rule. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDPredictsVarsDecodeTest, "Cadence.Unit.VD.PredictsVarsDecode",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDPredictsVarsDecodeTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD;
	using namespace UE::Cadence::VD::Test;

	const FPredictsVarsTestLayout Layout;
	if (!TestEqual(TEXT("the layout has five vars"), Layout.Properties.Num(), 5) || !TestNotNull(TEXT("each found"), Layout.Properties[4]))
	{
		return false;
	}

	TArray<FCadenceVDPredictsVar> Vars;
	const TArray<uint8> Blob = MakePredictsVarsBlob(-123456789012, 2.5, true, 2, 840);
	if (!TestTrue(TEXT("a blob of exactly the captured size decodes"), DecodePredictsVarsFromList(Layout.Properties, Blob, Vars)) || !TestEqual(TEXT("to five vars"), Vars.Num(), 5))
	{
		return false;
	}

	TestEqual(TEXT("int: name"), Vars[0].Name, FString(TEXT("Count")));
	TestEqual(TEXT("int: kind"), Vars[0].Kind, ECadenceVDPredictsVarKind::Int);
	TestEqual(TEXT("int: type"), Vars[0].Type, FString(TEXT("int")));
	TestEqual(TEXT("int: value text"), Vars[0].Value, FString(TEXT("-123456789012")));
	TestEqual(TEXT("int: exact value"), Vars[0].IntValue, int64(-123456789012));
	TestEqual(TEXT("float: name"), Vars[1].Name, FString(TEXT("PathTime")));
	TestEqual(TEXT("float: kind"), Vars[1].Kind, ECadenceVDPredictsVarKind::Float);
	TestEqual(TEXT("float: type"), Vars[1].Type, FString(TEXT("float")));
	TestEqual(TEXT("float: value text"), Vars[1].Value, FString(TEXT("2.5")));
	TestEqual(TEXT("float: exact value"), Vars[1].FloatValue, 2.5);
	TestEqual(TEXT("logic: name"), Vars[2].Name, FString(TEXT("bActive")));
	TestEqual(TEXT("logic: kind"), Vars[2].Kind, ECadenceVDPredictsVarKind::Logic);
	TestEqual(TEXT("logic: type"), Vars[2].Type, FString(TEXT("logic")));
	TestEqual(TEXT("logic: value text"), Vars[2].Value, FString(TEXT("true")));
	TestEqual(TEXT("logic: exact value"), Vars[2].IntValue, int64(1));
	TestEqual(TEXT("enum: name"), Vars[3].Name, FString(TEXT("Mode")));
	TestEqual(TEXT("enum: kind"), Vars[3].Kind, ECadenceVDPredictsVarKind::Enum);
	TestEqual(TEXT("enum: type is the enum's name without its mangling"), Vars[3].Type, Layout.Enum->GetName().RightChop(FString(TEXT("__verse_0x9ABCDEF0_")).Len()));
	TestTrue(TEXT("enum: which reads as the Verse name"), Vars[3].Type.StartsWith(TEXT("CadenceVDPredictsVarsTestEnum")));
	TestEqual(TEXT("enum: value text is the enumerator without its mangling"), Vars[3].Value, FString(TEXT("Running")));
	TestEqual(TEXT("enum: exact value"), Vars[3].IntValue, int64(2));
	TestEqual(TEXT("a mangled name reads as written in Verse"), Vars[4].Name, FString(TEXT("Speed")));
	TestEqual(TEXT("mangled var: kind"), Vars[4].Kind, ECadenceVDPredictsVarKind::Int);
	TestEqual(TEXT("mangled var: value text"), Vars[4].Value, FString(TEXT("840")));

	/** A second decode into the same array replaces the first's vars, a false bool reads as false, and an enumerator keeps its plain name. */
	if (TestTrue(TEXT("a second blob decodes"), DecodePredictsVarsFromList(Layout.Properties, MakePredictsVarsBlob(7, -0.25, false, 0), Vars)) && TestEqual(TEXT("again to five vars, not ten"), Vars.Num(), 5))
	{
		TestEqual(TEXT("the int follows the new blob"), Vars[0].IntValue, int64(7));
		TestEqual(TEXT("and its text"), Vars[0].Value, FString(TEXT("7")));
		TestEqual(TEXT("the float follows the new blob"), Vars[1].FloatValue, -0.25);
		TestEqual(TEXT("and its text"), Vars[1].Value, FString(TEXT("-0.25")));
		TestEqual(TEXT("the false logic is 0"), Vars[2].IntValue, int64(0));
		TestEqual(TEXT("and reads false"), Vars[2].Value, FString(TEXT("false")));
		TestEqual(TEXT("the enum follows the new blob"), Vars[3].IntValue, int64(0));
		TestEqual(TEXT("and reads by its name"), Vars[3].Value, FString(TEXT("Idle")));
	}

	/** A value the enum has no enumerator for reads as its number. */
	if (TestTrue(TEXT("a third blob decodes"), DecodePredictsVarsFromList(Layout.Properties, MakePredictsVarsBlob(0, 100.0, true, 9), Vars)) && TestEqual(TEXT("to five vars again"), Vars.Num(), 5))
	{
		TestEqual(TEXT("an unknown enumerator reads as its number"), Vars[3].Value, FString(TEXT("9")));
		TestEqual(TEXT("a whole float keeps one fractional digit"), Vars[1].Value, FString(TEXT("100.0")));
	}
	return true;
}

/** A blob that disagrees with the var list's captured size decodes to nothing, either way. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDPredictsVarsSizeMismatchTest, "Cadence.Unit.VD.PredictsVarsSizeMismatch",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDPredictsVarsSizeMismatchTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD;
	using namespace UE::Cadence::VD::Test;

	const FPredictsVarsTestLayout Layout;
	if (!TestEqual(TEXT("the layout has five vars"), Layout.Properties.Num(), 5))
	{
		return false;
	}

	TArray<uint8> Blob = MakePredictsVarsBlob(1, 1.0, true, 1);
	Blob.Pop();
	TArray<FCadenceVDPredictsVar> Vars;
	TestFalse(TEXT("a blob one byte short fails"), DecodePredictsVarsFromList(Layout.Properties, Blob, Vars));
	TestEqual(TEXT("and leaves the output empty"), Vars.Num(), 0);

	Blob = MakePredictsVarsBlob(1, 1.0, true, 1);
	Blob.Add(0);
	TestFalse(TEXT("a blob one byte long fails too"), DecodePredictsVarsFromList(Layout.Properties, Blob, Vars));
	TestEqual(TEXT("and leaves the output empty"), Vars.Num(), 0);

	/** A failed decode clears what an earlier one left. */
	TestTrue(TEXT("a whole blob decodes"), DecodePredictsVarsFromList(Layout.Properties, MakePredictsVarsBlob(1, 1.0, true, 1), Vars));
	Blob.Pop();
	Blob.Pop();
	TestFalse(TEXT("a short blob fails after it"), DecodePredictsVarsFromList(Layout.Properties, Blob, Vars));
	TestEqual(TEXT("and the earlier decode's vars are gone"), Vars.Num(), 0);
	return true;
}

/** The decode of a capture that holds an object reference: the reference reads as an Object var, by its class and its object's name, and the var after it is read where the reference ends. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDPredictsVarsObjectDecodeTest, "Cadence.Unit.VD.PredictsVarsObjectDecode",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDPredictsVarsObjectDecodeTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD;
	using namespace UE::Cadence::VD::Test;

	const FPredictsObjectVarTestLayout Layout;
	if (!TestEqual(TEXT("the layout has two vars"), Layout.Properties.Num(), 2) || !TestNotNull(TEXT("the reference found"), Layout.Properties[0]) || !TestNotNull(TEXT("the int found"), Layout.Properties[1]))
	{
		return false;
	}

	const FString Mangling(TEXT("__verse_0x9ABCDEF0_"));
	const TStrongObjectPtr<UInputAction> Referenced(NewObject<UInputAction>(GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), UInputAction::StaticClass(), FName(*(Mangling + TEXT("Referenced")))), RF_Transient));

	TArray<FCadenceVDPredictsVar> Vars;
	if (!TestTrue(TEXT("a capture with a reference decodes"), DecodePredictsVarsFromList(Layout.Properties, MakePredictsObjectVarBlob(Referenced.Get(), 42), Vars)) || !TestEqual(TEXT("to two vars"), Vars.Num(), 2))
	{
		return false;
	}

	TestEqual(TEXT("reference: name reads as written in Verse"), Vars[0].Name, FString(TEXT("Target")));
	TestEqual(TEXT("reference: kind"), Vars[0].Kind, ECadenceVDPredictsVarKind::Object);
	TestEqual(TEXT("reference: type is the property's class"), Vars[0].Type, UInputAction::StaticClass()->GetName());
	TestEqual(TEXT("reference: value text is the object's name without its mangling"), Vars[0].Value, Referenced->GetName().RightChop(Mangling.Len()));
	TestEqual(TEXT("the var after the reference: kind"), Vars[1].Kind, ECadenceVDPredictsVarKind::Int);
	TestEqual(TEXT("the var after the reference: exact value"), Vars[1].IntValue, int64(42));

	/** A capture outlives the object it references: once that object is garbage the reference reads None, and the var after it is still read. */
	UInputAction* Gone = NewObject<UInputAction>(GetTransientPackage(), NAME_None, RF_Transient);
	const TArray<uint8> GoneBlob = MakePredictsObjectVarBlob(Gone, 7);
	Gone->MarkAsGarbage();
	if (TestTrue(TEXT("a capture whose referenced object is garbage decodes"), DecodePredictsVarsFromList(Layout.Properties, GoneBlob, Vars)) && TestEqual(TEXT("to two vars"), Vars.Num(), 2))
	{
		TestEqual(TEXT("a reference to an object that is garbage reads None"), Vars[0].Value, FString(TEXT("None")));
		TestEqual(TEXT("and the var after it follows its blob"), Vars[1].IntValue, int64(7));
	}

	if (TestTrue(TEXT("a capture that references no object decodes"), DecodePredictsVarsFromList(Layout.Properties, MakePredictsObjectVarBlob(nullptr, 9), Vars)) && TestEqual(TEXT("to two vars"), Vars.Num(), 2))
	{
		TestEqual(TEXT("a reference to no object reads None"), Vars[0].Value, FString(TEXT("None")));
		TestEqual(TEXT("and it is still an Object var"), Vars[0].Kind, ECadenceVDPredictsVarKind::Object);
	}
	return true;
}

/**
 * The decode of a capture that holds options: an option reads as its value's kind, with a ? before its type, option{...} around a set value and
 * false for an unset one, and each var is read where the option before it ends.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDPredictsVarsOptionalDecodeTest, "Cadence.Unit.VD.PredictsVarsOptionalDecode",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDPredictsVarsOptionalDecodeTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD;
	using namespace UE::Cadence::VD::Test;

	const FPredictsOptionalVarTestLayout Layout;
	if (!TestEqual(TEXT("the layout has six vars"), Layout.Properties.Num(), 6) || !TestFalse(TEXT("every var of the layout found"), Layout.Properties.Contains(nullptr)))
	{
		return false;
	}

	const TStrongObjectPtr<UInputAction> Referenced(NewObject<UInputAction>(GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), UInputAction::StaticClass(), TEXT("CadenceVDOptionalReferenced")), RF_Transient));
	const FString ReferenceType = FString(TEXT("?")) + UInputAction::StaticClass()->GetName();
	const FString EnumType = FString(TEXT("?")) + Layout.Enum->GetName();

	TArray<FCadenceVDPredictsVar> Vars;
	const TArray<uint8> SetBlob = MakePredictsOptionalVarBlob(TOptional<int64>(5), TOptional<bool>(false), TOptional<const UObject*>(Referenced.Get()), TOptional<double>(1.5), TOptional<uint8>(1), 42);
	if (!TestTrue(TEXT("a capture of set options decodes"), DecodePredictsVarsFromList(Layout.Properties, SetBlob, Vars)) || !TestEqual(TEXT("to six vars"), Vars.Num(), 6))
	{
		return false;
	}

	TestEqual(TEXT("option of an int: name reads as written in Verse"), Vars[0].Name, FString(TEXT("Amount")));
	TestEqual(TEXT("option of an int: kind is its value's"), Vars[0].Kind, ECadenceVDPredictsVarKind::Int);
	TestEqual(TEXT("option of an int: type"), Vars[0].Type, FString(TEXT("?int")));
	TestEqual(TEXT("option of an int: value text"), Vars[0].Value, FString(TEXT("option{5}")));
	TestEqual(TEXT("option of an int: exact value"), Vars[0].IntValue, int64(5));
	TestEqual(TEXT("option of a logic: kind is its value's"), Vars[1].Kind, ECadenceVDPredictsVarKind::Logic);
	TestEqual(TEXT("option of a logic: type"), Vars[1].Type, FString(TEXT("?logic")));
	TestEqual(TEXT("option of a logic: a set false reads apart from an unset option"), Vars[1].Value, FString(TEXT("option{false}")));
	TestEqual(TEXT("option of a logic: exact value"), Vars[1].IntValue, int64(0));
	TestEqual(TEXT("option of a reference: kind is its value's"), Vars[2].Kind, ECadenceVDPredictsVarKind::Object);
	TestEqual(TEXT("option of a reference: type"), Vars[2].Type, ReferenceType);
	TestEqual(TEXT("option of a reference: value text"), Vars[2].Value, FString::Printf(TEXT("option{%s}"), *Referenced->GetName()));
	TestEqual(TEXT("option of a float: kind is its value's"), Vars[3].Kind, ECadenceVDPredictsVarKind::Float);
	TestEqual(TEXT("option of a float: type"), Vars[3].Type, FString(TEXT("?float")));
	TestEqual(TEXT("option of a float: value text"), Vars[3].Value, FString(TEXT("option{1.5}")));
	TestEqual(TEXT("option of a float: exact value"), Vars[3].FloatValue, 1.5);
	TestEqual(TEXT("option of an enum: kind is its value's"), Vars[4].Kind, ECadenceVDPredictsVarKind::Enum);
	TestEqual(TEXT("option of an enum: type"), Vars[4].Type, EnumType);
	TestEqual(TEXT("option of an enum: value text"), Vars[4].Value, FString(TEXT("option{Charging}")));
	TestEqual(TEXT("option of an enum: exact value"), Vars[4].IntValue, int64(1));
	TestEqual(TEXT("the var after the options: kind"), Vars[5].Kind, ECadenceVDPredictsVarKind::Int);
	TestEqual(TEXT("the var after the options: exact value"), Vars[5].IntValue, int64(42));

	const TArray<uint8> UnsetBlob = MakePredictsOptionalVarBlob(TOptional<int64>(), TOptional<bool>(), TOptional<const UObject*>(), TOptional<double>(), TOptional<uint8>(), 7);
	if (TestTrue(TEXT("a capture of unset options decodes"), DecodePredictsVarsFromList(Layout.Properties, UnsetBlob, Vars)) && TestEqual(TEXT("to six vars"), Vars.Num(), 6))
	{
		TestEqual(TEXT("an unset option of an int reads false"), Vars[0].Value, FString(TEXT("false")));
		TestEqual(TEXT("and keeps its kind"), Vars[0].Kind, ECadenceVDPredictsVarKind::Int);
		TestEqual(TEXT("and its type"), Vars[0].Type, FString(TEXT("?int")));
		TestEqual(TEXT("and has no exact value"), Vars[0].IntValue, int64(0));
		TestEqual(TEXT("an unset option of a logic reads false"), Vars[1].Value, FString(TEXT("false")));
		TestEqual(TEXT("and keeps its kind"), Vars[1].Kind, ECadenceVDPredictsVarKind::Logic);
		TestEqual(TEXT("an unset option of a reference reads false"), Vars[2].Value, FString(TEXT("false")));
		TestEqual(TEXT("and keeps its kind"), Vars[2].Kind, ECadenceVDPredictsVarKind::Object);
		TestEqual(TEXT("and its type"), Vars[2].Type, ReferenceType);
		TestEqual(TEXT("an unset option of a float reads false"), Vars[3].Value, FString(TEXT("false")));
		TestEqual(TEXT("and keeps its kind"), Vars[3].Kind, ECadenceVDPredictsVarKind::Float);
		TestEqual(TEXT("and its type"), Vars[3].Type, FString(TEXT("?float")));
		TestEqual(TEXT("and has no exact value"), Vars[3].FloatValue, 0.0);
		TestEqual(TEXT("an unset option of an enum reads false"), Vars[4].Value, FString(TEXT("false")));
		TestEqual(TEXT("and keeps its kind"), Vars[4].Kind, ECadenceVDPredictsVarKind::Enum);
		TestEqual(TEXT("and its type"), Vars[4].Type, EnumType);
		TestEqual(TEXT("and the var after the options follows its blob"), Vars[5].IntValue, int64(7));
	}

	/** A capture outlives the object it references: a rewind restores a set option whose object is gone as unset, and the decode reads it so. */
	UInputAction* Gone = NewObject<UInputAction>(GetTransientPackage(), NAME_None, RF_Transient);
	const TArray<uint8> GoneBlob = MakePredictsOptionalVarBlob(TOptional<int64>(5), TOptional<bool>(true), TOptional<const UObject*>(Gone), TOptional<double>(0.0), TOptional<uint8>(0), 9);
	Gone->MarkAsGarbage();
	if (TestTrue(TEXT("a capture whose referenced object is garbage decodes"), DecodePredictsVarsFromList(Layout.Properties, GoneBlob, Vars)) && TestEqual(TEXT("to six vars"), Vars.Num(), 6))
	{
		TestEqual(TEXT("a set option of a reference to an object that is garbage reads false"), Vars[2].Value, FString(TEXT("false")));
		TestEqual(TEXT("a set true option of a logic reads option{true}"), Vars[1].Value, FString(TEXT("option{true}")));
		TestEqual(TEXT("a set zero option of a float reads apart from an unset option"), Vars[3].Value, FString(TEXT("option{0.0}")));
		TestEqual(TEXT("a set option of an enum's enumerator 0 reads apart from an unset option"), Vars[4].Value, FString(TEXT("option{Idle}")));
		TestEqual(TEXT("and the var after the options follows its blob"), Vars[5].IntValue, int64(9));
	}

	TArray<uint8> ShortBlob = SetBlob;
	ShortBlob.Pop();
	TestFalse(TEXT("a blob one byte short fails"), DecodePredictsVarsFromList(Layout.Properties, ShortBlob, Vars));
	TestEqual(TEXT("and leaves the output empty"), Vars.Num(), 0);
	return true;
}

/**
 * The live read of options, which the filing uses for an object the state cache holds no capture of: an option read from its property's own
 * layout reads as a capture of it decodes.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDPredictsVarsOptionalLiveTest, "Cadence.Unit.VD.PredictsVarsOptionalLive",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDPredictsVarsOptionalLiveTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD;
	using namespace UE::Cadence::VD::Test;

	const FPredictsOptionalVarTestLayout Layout;
	if (!TestEqual(TEXT("the layout has six vars"), Layout.Properties.Num(), 6) || !TestFalse(TEXT("every var of the layout found"), Layout.Properties.Contains(nullptr)))
	{
		return false;
	}

	const TStrongObjectPtr<UInputAction> Referenced(NewObject<UInputAction>(GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), UInputAction::StaticClass(), TEXT("CadenceVDOptionalLiveReferenced")), RF_Transient));
	const FString ReferenceType = FString(TEXT("?")) + UInputAction::StaticClass()->GetName();
	const FString EnumType = FString(TEXT("?")) + Layout.Enum->GetName();

	/** One instance of the layout's struct, standing in for the object the vars are read from. Its options start unset. */
	FStructOnScope Instance(Layout.Owner.Get());
	uint8* Container = Instance.GetStructMemory();
	CastField<FInt64Property>(Layout.Properties[5])->SetPropertyValue_InContainer(Container, 42);

	auto&& ReadLive = [&Layout, Container](TArray<FCadenceVDPredictsVar>& OutVars)
	{
		OutVars.Reset();
		for (const FProperty* Property : Layout.Properties)
		{
			if (!Private::AppendVarValues(Private::DemangleVerseName(Property->GetFName()), *Property, Property->ContainerPtrToValuePtr<void>(Container), /*bCaptured*/ false, OutVars))
			{
				return false;
			}
		}
		return true;
	};

	/** Marks the option at VarIndex set and gives where its value is, for the value's property to write. */
	auto&& SetOption = [&Layout, Container](int32 VarIndex)
	{
		const FOptionalProperty* Option = CastField<FOptionalProperty>(Layout.Properties[VarIndex]);
		return Option->MarkSetAndGetInitializedValuePointerToReplace(Option->ContainerPtrToValuePtr<void>(Container));
	};

	TArray<FCadenceVDPredictsVar> Vars;
	const TArray<FString> OptionTypes = { TEXT("?int"), TEXT("?logic"), ReferenceType, TEXT("?float"), EnumType };

	/** Reads the vars live and checks that every option reads unset: false, with its type and no exact value. */
	auto&& TestOptionsReadUnset = [this, &ReadLive, &Vars, &OptionTypes](const TCHAR* When)
	{
		if (!TestTrue(FString::Printf(TEXT("%s read live"), When), ReadLive(Vars)) || !TestEqual(TEXT("as six vars"), Vars.Num(), 6))
		{
			return;
		}
		for (int32 OptionIndex = 0; OptionIndex < OptionTypes.Num(); ++OptionIndex)
		{
			const FCadenceVDPredictsVar& Var = Vars[OptionIndex];
			TestEqual(FString::Printf(TEXT("%s: %s reads false"), When, *Var.Name), Var.Value, FString(TEXT("false")));
			TestEqual(FString::Printf(TEXT("%s: %s keeps its type"), When, *Var.Name), Var.Type, OptionTypes[OptionIndex]);
			TestTrue(FString::Printf(TEXT("%s: %s has no exact value"), When, *Var.Name), Var.IntValue == 0 && Var.FloatValue == 0.0);
		}
		TestEqual(FString::Printf(TEXT("%s: the var after the options reads its own value"), When), Vars[5].IntValue, int64(42));
	};

	TestOptionsReadUnset(TEXT("options never set"));

	Layout.GetOptionValueProperty<FInt64Property>(0)->SetPropertyValue(SetOption(0), 5);
	Layout.GetOptionValueProperty<FBoolProperty>(1)->SetPropertyValue(SetOption(1), false);
	Layout.GetOptionValueProperty<FObjectProperty>(2)->SetObjectPropertyValue(SetOption(2), Referenced.Get());
	Layout.GetOptionValueProperty<FDoubleProperty>(3)->SetPropertyValue(SetOption(3), 1.5);
	Layout.GetOptionValueProperty<FEnumProperty>(4)->GetUnderlyingProperty()->SetIntPropertyValue(SetOption(4), int64(1));
	if (TestTrue(TEXT("set options read live"), ReadLive(Vars)) && TestEqual(TEXT("as six vars"), Vars.Num(), 6))
	{
		TestEqual(TEXT("a set option of an int: value text"), Vars[0].Value, FString(TEXT("option{5}")));
		TestEqual(TEXT("a set option of an int: exact value"), Vars[0].IntValue, int64(5));
		TestEqual(TEXT("a set option of an int: kind is its value's"), Vars[0].Kind, ECadenceVDPredictsVarKind::Int);
		TestEqual(TEXT("a set false option of a logic reads apart from an unset option"), Vars[1].Value, FString(TEXT("option{false}")));
		TestEqual(TEXT("a set option of a logic: exact value"), Vars[1].IntValue, int64(0));
		TestEqual(TEXT("a set option of a reference: value text"), Vars[2].Value, FString::Printf(TEXT("option{%s}"), *Referenced->GetName()));
		TestEqual(TEXT("a set option of a reference: type"), Vars[2].Type, ReferenceType);
		TestEqual(TEXT("a set option of a float: value text"), Vars[3].Value, FString(TEXT("option{1.5}")));
		TestEqual(TEXT("a set option of a float: exact value"), Vars[3].FloatValue, 1.5);
		TestEqual(TEXT("a set option of an enum: value text"), Vars[4].Value, FString(TEXT("option{Charging}")));
		TestEqual(TEXT("a set option of an enum: exact value"), Vars[4].IntValue, int64(1));
		TestEqual(TEXT("a set option of an enum: type"), Vars[4].Type, EnumType);
		TestEqual(TEXT("the var after the options reads its own value"), Vars[5].IntValue, int64(42));
	}

	for (const FProperty* Property : Layout.Properties)
	{
		if (const FOptionalProperty* Option = CastField<FOptionalProperty>(Property))
		{
			Option->MarkUnset(Option->ContainerPtrToValuePtr<void>(Container));
		}
	}
	TestOptionsReadUnset(TEXT("options unset again"));
	return true;
}

/**
 * Options of options, decoded from a capture and read live: each option around the value adds a ? to the type and, when set, an option{...} to
 * the value, an unset option inside set ones reads false inside theirs, and neither read has a depth it stops at.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDPredictsVarsNestedOptionalTest, "Cadence.Unit.VD.PredictsVarsNestedOptional",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDPredictsVarsNestedOptionalTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD;
	using namespace UE::Cadence::VD::Test;

	const FPredictsNestedOptionalVarTestLayout Layout;
	if (!TestEqual(TEXT("the layout has three vars"), Layout.Properties.Num(), 3) || !TestFalse(TEXT("every var of the layout found"), Layout.Properties.Contains(nullptr)))
	{
		return false;
	}

	constexpr int32 NestedDepth = FPredictsNestedOptionalVarTestLayout::NestedDepth;
	constexpr int32 DeepDepth = FPredictsNestedOptionalVarTestLayout::DeepDepth;
	const FString DeepType = FString::ChrN(DeepDepth, TEXT('?')) + TEXT("int");

	/** One instance of the layout's struct, standing in for the object the vars are read live from. */
	FStructOnScope Instance(Layout.Owner.Get());
	uint8* Container = Instance.GetStructMemory();

	/** Sets the outer NumSet options of the var Property in Container: with every option set the int inside is Value, else the next option in is unset. */
	auto&& SetLive = [Container](const FProperty* Property, int32 NumSet, int64 Value)
	{
		const FProperty* Current = Property;
		void* Address = Current->ContainerPtrToValuePtr<void>(Container);
		for (int32 Level = 0; Level < NumSet; ++Level)
		{
			const FOptionalProperty* Option = CastFieldChecked<FOptionalProperty>(Current);
			Address = Option->MarkSetAndGetInitializedValuePointerToReplace(Address);
			Current = Option->GetValueProperty();
		}

		if (const FOptionalProperty* UnsetOption = CastField<FOptionalProperty>(Current))
		{
			UnsetOption->MarkUnset(Address);
		}
		else
		{
			CastFieldChecked<FInt64Property>(Current)->SetPropertyValue(Address, Value);
		}
	};

	/** How many of each var's options are set, outermost first, and what the var then reads. Deep's text is its value inside one option{...} per set option. */
	struct FNestedState
	{
		const TCHAR* Name;
		int32 NumNestedSet;
		int64 NestedValue;
		const TCHAR* NestedText;
		int32 NumDeepSet;
		int64 DeepValue;
		const TCHAR* DeepInnerText;
		int64 Count;
	};
	const FNestedState States[] = {
		{ TEXT("every option set"), NestedDepth, 5, TEXT("option{option{5}}"), DeepDepth, 6, TEXT("6"), 42 },
		{ TEXT("an unset option inside set ones"), 1, 0, TEXT("option{false}"), 3, 0, TEXT("false"), 7 },
		{ TEXT("the outermost option unset"), 0, 0, TEXT("false"), 0, 0, TEXT("false"), 9 },
	};

	for (const FNestedState& State : States)
	{
		FString DeepText = State.DeepInnerText;
		for (int32 Level = 0; Level < State.NumDeepSet; ++Level)
		{
			DeepText = FString::Printf(TEXT("option{%s}"), *DeepText);
		}

		auto&& TestVarsRead = [this, &State, &DeepType, &DeepText](const TCHAR* Read, const TArray<FCadenceVDPredictsVar>& Vars)
		{
			if (!TestEqual(FString::Printf(TEXT("%s, %s: three vars"), State.Name, Read), Vars.Num(), 3))
			{
				return;
			}
			TestEqual(FString::Printf(TEXT("%s, %s: the option of an option of an int has its value's kind"), State.Name, Read), Vars[0].Kind, ECadenceVDPredictsVarKind::Int);
			TestEqual(FString::Printf(TEXT("%s, %s: and a ? for each option in its type"), State.Name, Read), Vars[0].Type, FString(TEXT("??int")));
			TestEqual(FString::Printf(TEXT("%s, %s: and its value text"), State.Name, Read), Vars[0].Value, FString(State.NestedText));
			TestEqual(FString::Printf(TEXT("%s, %s: and its exact value"), State.Name, Read), Vars[0].IntValue, State.NestedValue);
			TestEqual(FString::Printf(TEXT("%s, %s: the int inside %d options has a ? for each in its type"), State.Name, Read, FPredictsNestedOptionalVarTestLayout::DeepDepth), Vars[1].Type, DeepType);
			TestEqual(FString::Printf(TEXT("%s, %s: and its value text"), State.Name, Read), Vars[1].Value, DeepText);
			TestEqual(FString::Printf(TEXT("%s, %s: and its exact value"), State.Name, Read), Vars[1].IntValue, State.DeepValue);
			TestEqual(FString::Printf(TEXT("%s, %s: the var after the options reads its own value"), State.Name, Read), Vars[2].IntValue, State.Count);
		};

		TArray<uint8> Blob;
		AppendNestedOptionCapture(Blob, NestedDepth, State.NumNestedSet, State.NestedValue);
		AppendNestedOptionCapture(Blob, DeepDepth, State.NumDeepSet, State.DeepValue);
		AppendValue<int64>(Blob, State.Count);

		TArray<FCadenceVDPredictsVar> Vars;
		if (TestTrue(FString::Printf(TEXT("%s: a capture decodes"), State.Name), DecodePredictsVarsFromList(Layout.Properties, Blob, Vars)))
		{
			TestVarsRead(TEXT("decoded"), Vars);
		}

		SetLive(Layout.Properties[0], State.NumNestedSet, State.NestedValue);
		SetLive(Layout.Properties[1], State.NumDeepSet, State.DeepValue);
		CastField<FInt64Property>(Layout.Properties[2])->SetPropertyValue_InContainer(Container, State.Count);

		Vars.Reset();
		bool bReadLive = true;
		for (const FProperty* Property : Layout.Properties)
		{
			bReadLive = bReadLive && Private::AppendVarValues(Private::DemangleVerseName(Property->GetFName()), *Property, Property->ContainerPtrToValuePtr<void>(Container), /*bCaptured*/ false, Vars);
		}
		if (TestTrue(FString::Printf(TEXT("%s: the vars read live"), State.Name), bReadLive))
		{
			TestVarsRead(TEXT("read live"), Vars);
		}
	}
	return true;
}

/** An object with no vars produces no entry: nothing is filed, and a payload built from inputs alone has the one category. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDPredictsVarsZeroVarsNoEntryTest, "Cadence.Unit.VD.PredictsVarsZeroVarsNoEntry",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDPredictsVarsZeroVarsNoEntryTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD;
	using namespace UE::Cadence::VD::Test;

	constexpr int32 ParticleId = 7;
	Private::FAccumulator Accumulator;
	FCadenceVDStats Stats;
	AccumulatePhysicsInputFrame(Accumulator, ParticleId, MakeInputFrame(int64(10) << 6, 10, FCadenceVDFrameInfo::ResimKindForward, 1), Stats);

	TArray<FCadenceVDPredictsVar> Vars;
	TestTrue(TEXT("an empty var list decodes an empty blob"), DecodePredictsVarsFromList(TConstArrayView<const FProperty*>(), TConstArrayView<uint8>(), Vars));
	TestEqual(TEXT("to no vars"), Vars.Num(), 0);

	AccumulatePhysicsPredictsVarsFrame(Accumulator, ParticleId, MakePredictsVarsFrame(int64(10) << 6, 10, FCadenceVDFrameInfo::ResimKindForward, 0), Stats);
	const Private::FAccumulated* Accumulated = Accumulator.Find(ParticleId);
	if (!TestNotNull(TEXT("the particle has its input frame"), Accumulated))
	{
		return false;
	}
	TestEqual(TEXT("a frame without vars files no predicts vars entry"), Accumulated->VarsFrames.Num(), 0);
	TestEqual(TEXT("and counts none emitted"), Stats.PredictsVarFramesEmitted, 0);
	TestEqual(TEXT("nor unmapped"), Stats.PredictsVarObjectsUnmapped, 0);

	const Chaos::VisualDebugger::FChaosVDParticleExtraData Payload = Private::BuildPayload(*Accumulated);
	if (TestEqual(TEXT("so the payload of an accumulator with inputs only has one category"), Payload.Categories.Num(), 1))
	{
		TestEqual(TEXT("which is the inputs"), Payload.Categories[0].CategoryName, FName(TEXT("Cadence Inputs")));
	}
	return true;
}

/**
 * The stamp fields of the frames a game-thread frame files: the step and the fraction of the next step, decoded from the stamp once in the
 * frame info, copied to every input and vars frame, and read back from the payload.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDStampFieldsTest, "Cadence.Unit.VD.StampFields",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDStampFieldsTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD;
	using namespace UE::Cadence::VD::Test;

	{
		const int64 Stamp = UCadenceSubsystem::EncodeStamp(1234, 0.1875);
		const FCadenceVDFrameInfo FrameInfo = MakeFrameInfo(Stamp, 40, FCadenceVDFrameInfo::ResimKindForward);

		const FCadenceVDInputFrame InputFrame = Private::MakeInputFrameFields(FrameInfo);
		TestEqual(TEXT("an input frame keeps the stamp"), InputFrame.EncodedStamp, Stamp);
		TestEqual(TEXT("and has its step"), InputFrame.Step, int64(1234));
		TestEqual(TEXT("and its fraction"), InputFrame.SubStepFraction, 0.1875f, 1.e-6f);
		TestEqual(TEXT("and the frame number"), InputFrame.CadenceFrameNumber, uint64(40));

		const FCadenceVDPredictsVarsFrame VarsFrame = Private::MakePredictsVarsFrameFields(FrameInfo);
		TestEqual(TEXT("a vars frame keeps the stamp"), VarsFrame.EncodedStamp, Stamp);
		TestEqual(TEXT("and has its step"), VarsFrame.Step, int64(1234));
		TestEqual(TEXT("and its fraction"), VarsFrame.SubStepFraction, 0.1875f, 1.e-6f);
		TestEqual(TEXT("and the frame number"), VarsFrame.CadenceFrameNumber, uint64(40));
	}

	{
		const FCadenceVDFrameInfo FrameInfo = MakeFrameInfo(INDEX_NONE, 0, FCadenceVDFrameInfo::ResimKindForward);

		const FCadenceVDInputFrame InputFrame = Private::MakeInputFrameFields(FrameInfo);
		TestEqual(TEXT("an input frame with no stamp has no step"), InputFrame.Step, static_cast<int64>(INDEX_NONE));
		TestEqual(TEXT("and a fraction of 0"), InputFrame.SubStepFraction, 0.0f);

		const FCadenceVDPredictsVarsFrame VarsFrame = Private::MakePredictsVarsFrameFields(FrameInfo);
		TestEqual(TEXT("a vars frame with no stamp has no step"), VarsFrame.Step, static_cast<int64>(INDEX_NONE));
		TestEqual(TEXT("and a fraction of 0"), VarsFrame.SubStepFraction, 0.0f);

		Private::FAccumulator Accumulator;
		FCadenceVDStats Stats;
		AccumulatePhysicsInputFrame(Accumulator, 7, MakeInputFrame(INDEX_NONE, 0, FCadenceVDFrameInfo::ResimKindForward, 0), Stats);
		const Chaos::VisualDebugger::FChaosVDParticleExtraData Payload = Private::BuildPayload(Accumulator.FindChecked(7));
		if (TestEqual(TEXT("a frame with no stamp files one entry"), Payload.Categories.Num(), 1) && TestEqual(TEXT("holding one frame"), Payload.Categories[0].Entries.Num(), 1))
		{
			FCadenceVDInputFrame Decoded;
			if (TestTrue(TEXT("which reads back whole"), DecodeInputFrame(Payload.Categories[0].Entries[0], Decoded)))
			{
				TestEqual(TEXT("with step INDEX_NONE"), Decoded.Step, static_cast<int64>(INDEX_NONE));
				TestEqual(TEXT("and fraction 0"), Decoded.SubStepFraction, 0.0f);
			}
		}
	}
	return true;
}

/** Predict var frames accumulate as a second category of the particle's payload, count against the cap, and are counted when no particle holds them. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDPredictsVarsAccumulatorTest, "Cadence.Unit.VD.PredictsVarsAccumulator",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDPredictsVarsAccumulatorTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD;
	using namespace UE::Cadence::VD::Test;

	constexpr int32 ParticleId = 7;
	const int64 Stamp = int64(4321) << 6;
	Private::FAccumulator Accumulator;
	FCadenceVDStats Stats;
	AccumulatePhysicsInputFrame(Accumulator, ParticleId, MakeInputFrame(Stamp, 40, FCadenceVDFrameInfo::ResimKindForward, 1), Stats);
	AccumulatePhysicsPredictsVarsFrame(Accumulator, ParticleId, MakePredictsVarsFrame(Stamp, 40, FCadenceVDFrameInfo::ResimKindForward, 2), Stats);
	AccumulatePhysicsPredictsVarsFrame(Accumulator, ParticleId, MakePredictsVarsFrame(UCadenceSubsystem::EncodeStamp(4319, 0.1875), 38, FCadenceVDFrameInfo::ResimKindResimFrame, 1), Stats);
	TestEqual(TEXT("two frames with vars count as emitted"), Stats.PredictsVarFramesEmitted, 2);

	const Private::FAccumulated* Accumulated = Accumulator.Find(ParticleId);
	if (!TestNotNull(TEXT("the particle has an entry"), Accumulated))
	{
		return false;
	}
	const Chaos::VisualDebugger::FChaosVDParticleExtraData Payload = Private::BuildPayload(*Accumulated);
	if (!TestEqual(TEXT("the payload holds the inputs and the predicts vars"), Payload.Categories.Num(), 2))
	{
		return false;
	}
	TestEqual(TEXT("inputs first"), Payload.Categories[0].CategoryName, FName(TEXT("Cadence Inputs")));
	const Chaos::VisualDebugger::FChaosVDExtraDataCategory& Category = Payload.Categories[1];
	TestEqual(TEXT("predicts vars second"), Category.CategoryName, FName(TEXT("Cadence Predicts Vars")));
	TestEqual(TEXT("through the CadencePredictsVars channel"), Category.SourceChannelId, FName(TEXT("CadencePredictsVars")));
	if (TestEqual(TEXT("with one entry per game-thread frame"), Category.Entries.Num(), 2))
	{
		TestEqual(TEXT("an FCadenceVDPredictsVarsFrame"), Category.Entries[0].StructTypePath, FName(*FCadenceVDPredictsVarsFrame::StaticStruct()->GetPathName()));

		FCadenceVDPredictsVarsFrame Decoded;
		if (TestTrue(TEXT("the second entry reads back whole"), DecodeRecord(Category.Entries[1].Bytes, Decoded)))
		{
			TestEqual(TEXT("in order: frame number"), Decoded.CadenceFrameNumber, uint64(38));
			TestEqual(TEXT("step"), Decoded.Step, int64(4319));
			TestEqual(TEXT("sub-step fraction"), Decoded.SubStepFraction, 0.1875f, 1.e-6f);
			TestEqual(TEXT("resim kind"), Decoded.ResimKind, ECadenceVDResimKind::ResimFrame);
			TestEqual(TEXT("object name"), Decoded.ObjectName, FString(TEXT("CadenceVDTestObject")));
			TestTrue(TEXT("from the state cache"), Decoded.bFromStateCache);
			if (TestEqual(TEXT("vars"), Decoded.Vars.Num(), 1))
			{
				TestEqual(TEXT("var name"), Decoded.Vars[0].Name, FString(TEXT("PathTime")));
				TestEqual(TEXT("var kind"), Decoded.Vars[0].Kind, ECadenceVDPredictsVarKind::Float);
				TestEqual(TEXT("var type"), Decoded.Vars[0].Type, FString(TEXT("float")));
				TestEqual(TEXT("var value text"), Decoded.Vars[0].Value, FString(TEXT("0.0")));
			}
		}
	}

	/** A particle that holds only predicts vars has a payload with just that category. */
	AccumulatePhysicsPredictsVarsFrame(Accumulator, 9, MakePredictsVarsFrame(Stamp, 40, FCadenceVDFrameInfo::ResimKindForward, 1), Stats);
	TestEqual(TEXT("a predicts-vars-only particle's payload has one category"), Private::BuildPayload(Accumulator.FindChecked(9)).Categories.Num(), 1);

	/** An object without a particle is counted, once per frame, and never filed. */
	AccumulatePhysicsPredictsVarsFrame(Accumulator, INDEX_NONE, MakePredictsVarsFrame(Stamp, 40, FCadenceVDFrameInfo::ResimKindForward, 3), Stats);
	TestEqual(TEXT("an unmapped object is counted"), Stats.PredictsVarObjectsUnmapped, 1);
	TestEqual(TEXT("and not an emitted frame"), Stats.PredictsVarFramesEmitted, 3);
	TestFalse(TEXT("and adds no INDEX_NONE particle"), Accumulator.Contains(INDEX_NONE));

	/** Each category is cut on its own across a stalled step: a particle with few inputs and too many var frames loses only its oldest var frames. */
	Private::FPendingRecords Pending;
	Pending.LastFlushPhysicsStep = 5;
	TArray<TPair<int32, Private::FAccumulated>> Traced;
	AccumulatePhysicsInputFrame(Pending.Accumulator, ParticleId, MakeInputFrame(Stamp, 100, FCadenceVDFrameInfo::ResimKindForward, 0), Stats);
	for (int32 FrameIndex = 0; FrameIndex < MaxEntriesPerCategory + 1; ++FrameIndex)
	{
		AccumulatePhysicsPredictsVarsFrame(Pending.Accumulator, ParticleId, MakePredictsVarsFrame(Stamp, 100 + FrameIndex, FCadenceVDFrameInfo::ResimKindForward, 1), Stats);
	}
	const auto Capture = [&Traced](int32 TracedParticleId, const Private::FAccumulated& Flushed)
	{
		Traced.Emplace(TracedParticleId, Flushed);
	};
	TestFalse(TEXT("over the limit the stalled step keeps them"), Private::FlushRecords(Pending, 5, Stats, Capture));
	TestEqual(TEXT("tracing nothing"), Traced.Num(), 0);
	TestEqual(TEXT("cutting the oldest var frame"), Stats.RecordEntriesDropped, 1);
	const Private::FAccumulated& Kept = Pending.Accumulator.FindChecked(ParticleId);
	TestEqual(TEXT("to the limit"), Kept.VarsFrames.Num(), MaxEntriesPerCategory);
	TestEqual(TEXT("the oldest first"), Kept.VarsFrames[0].CadenceFrameNumber, uint64(101));
	TestEqual(TEXT("and the input frame untouched"), Kept.InputFrames.Num(), 1);
	return true;
}

/**
 * The source stamp rides at the end of the predicts-vars record, a top-level field of a positional record: it round-trips, and a record
 * written before the field existed is short by it, so reading one runs past its end and sets the reader's error.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDPredictsVarsSourceStampTest, "Cadence.Unit.VD.PredictsVarsSourceStamp",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDPredictsVarsSourceStampTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD;
	using namespace UE::Cadence::VD::Test;

	constexpr int32 ParticleId = 7;
	constexpr int64 SourceStamp = 4317;
	FCadenceVDStats Stats;

	/** The record as the accumulator files it, with the stamp the source holds, and the bytes the viewer would be handed. */
	const auto FileAndGetBytes = [&Stats](const FCadenceVDPredictsVarsFrame& VarsFrame, TArray<uint8>& OutBytes)
	{
		Private::FAccumulator Accumulator;
		AccumulatePhysicsPredictsVarsFrame(Accumulator, ParticleId, FCadenceVDPredictsVarsFrame(VarsFrame), Stats);
		const Private::FAccumulated* Accumulated = Accumulator.Find(ParticleId);
		if (Accumulated == nullptr)
		{
			return false;
		}
		const Chaos::VisualDebugger::FChaosVDParticleExtraData Payload = Private::BuildPayload(*Accumulated);
		if (Payload.Categories.Num() != 1 || Payload.Categories[0].Entries.Num() != 1)
		{
			return false;
		}
		OutBytes = Payload.Categories[0].Entries[0].Bytes;
		return true;
	};

	FCadenceVDPredictsVarsFrame Filed = MakePredictsVarsFrame(UCadenceSubsystem::EncodeStamp(4321, 0.0), 40, FCadenceVDFrameInfo::ResimKindForward, 2);
	TestEqual(TEXT("a record carries no source stamp until one is filled in"), Filed.SourceStamp, int64(INDEX_NONE));
	Filed.SourceStamp = SourceStamp;

	TArray<uint8> Bytes;
	if (!TestTrue(TEXT("the record files as one entry"), FileAndGetBytes(Filed, Bytes)))
	{
		return false;
	}

	FCadenceVDPredictsVarsFrame Decoded;
	{
		if (TestTrue(TEXT("the record reads back whole"), DecodeRecord(Bytes, Decoded)))
		{
			TestEqual(TEXT("the source stamp reads back"), Decoded.SourceStamp, SourceStamp);
			TestEqual(TEXT("with the vars before it"), Decoded.Vars.Num(), 2);
			TestEqual(TEXT("and the frame's own stamp apart from it"), Decoded.Step, int64(4321));
		}
	}

	/**
	 * A record from before the field is the same bytes without its last eight. It doesn't read back: the viewer skips an entry that doesn't read
	 * whole, so a recording made before the field loses its predicts-vars entries. That format change is accepted while the record is unreleased.
	 */
	if (!TestTrue(TEXT("the source stamp is the record's last eight bytes"), Bytes.Num() > static_cast<int32>(sizeof(int64))))
	{
		return false;
	}
	const TArray<uint8> OldBytes(Bytes.GetData(), Bytes.Num() - static_cast<int32>(sizeof(int64)));
	FCadenceVDPredictsVarsFrame OldDecoded;
	TestFalse(TEXT("an old record is short by the stamp, so the viewer skips the entry"), DecodeRecord(OldBytes, OldDecoded));
	return true;
}

/**
 * A server's filing of one tracked source: the tracked object and every related object the source names that has vars each file a frame under the
 * source's one particle, and an object without vars files nothing. A stand-in for an entity and its components: UInputAction objects hold the one
 * var the resolver lists (bConsumeInput), and the transient package holds none.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDPredictsVarsRelatedObjectsTest, "Cadence.Unit.VD.PredictsVarsRelatedObjects",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDPredictsVarsRelatedObjectsTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD;
	using namespace UE::Cadence::VD::Test;

	UInputAction* ConsumingAction = NewObject<UInputAction>(GetTransientPackage(), TEXT("IA_CadenceVDRelatedConsuming"));
	UInputAction* PassingAction = NewObject<UInputAction>(GetTransientPackage(), TEXT("IA_CadenceVDRelatedPassing"));
	const FGCObjectScopeGuard ConsumingGuard(ConsumingAction);
	const FGCObjectScopeGuard PassingGuard(PassingAction);
	ConsumingAction->bConsumeInput = true;
	PassingAction->bConsumeInput = false;

	const FBoolProperty* ConsumeProperty = FindFProperty<FBoolProperty>(UInputAction::StaticClass(), TEXT("bConsumeInput"));
	if (!TestNotNull(TEXT("the stand-in var exists"), ConsumeProperty))
	{
		return false;
	}
	const FPredictsVarsResolver Resolver = [ConsumeProperty](const UObject& Object, TArray<const FProperty*>& OutVars)
	{
		if (Object.IsA<UInputAction>())
		{
			OutVars.Add(ConsumeProperty);
		}
	};

	constexpr int32 ParticleId = 7;
	int32 ParticleLookups = 0;
	const auto FindParticle = [&ParticleLookups]()
	{
		++ParticleLookups;
		return Private::FRecordParticleIds{ ParticleId, INDEX_NONE };
	};
	FCadenceVDPredictsVarsFrame FrameFields = MakePredictsVarsFrame(int64(10) << 6, 10, FCadenceVDFrameInfo::ResimKindForward, 0);
	FrameFields.bFromStateCache = false;

	/** The tracked object (as the entity source's transform component) has no vars; the two components do, and a third related object has none. */
	const FRelatedObjectsTestSource Source({ ConsumingAction, GetTransientPackage(), PassingAction });
	FTestRecordTargets Records;
	const Private::FAccumulator& Accumulator = Records.Pending;
	FCadenceVDStats Stats;
	Private::FilePredictsVarsOfSource(Records.Targets, Source, *GetTransientPackage(), Resolver, FindParticle, FrameFields, nullptr, Stats);
	TestEqual(TEXT("one particle holds the frames"), Accumulator.Num(), 1);
	const Private::FAccumulated* Accumulated = Accumulator.Find(ParticleId);
	if (!TestNotNull(TEXT("the source's particle has an entry"), Accumulated) || !TestEqual(TEXT("with one frame per object with vars, and none for the others"), Accumulated->VarsFrames.Num(), 2))
	{
		return false;
	}
	TestEqual(TEXT("the first related object's name"), Accumulated->VarsFrames[0].ObjectName, ConsumingAction->GetName());
	TestEqual(TEXT("the second related object's name"), Accumulated->VarsFrames[1].ObjectName, PassingAction->GetName());
	TestFalse(TEXT("read live, not from the state cache"), Accumulated->VarsFrames[0].bFromStateCache);
	TestEqual(TEXT("the frame fields are the frame's"), Accumulated->VarsFrames[0].CadenceFrameNumber, uint64(10));
	if (TestEqual(TEXT("each frame holds the object's var"), Accumulated->VarsFrames[0].Vars.Num(), 1) && TestEqual(TEXT("one var in the other"), Accumulated->VarsFrames[1].Vars.Num(), 1))
	{
		TestEqual(TEXT("logic kind"), Accumulated->VarsFrames[0].Vars[0].Kind, ECadenceVDPredictsVarKind::Logic);
		TestEqual(TEXT("logic type"), Accumulated->VarsFrames[0].Vars[0].Type, FString(TEXT("logic")));
		TestEqual(TEXT("the first object's live value"), Accumulated->VarsFrames[0].Vars[0].IntValue, int64(1));
		TestEqual(TEXT("which reads true"), Accumulated->VarsFrames[0].Vars[0].Value, FString(TEXT("true")));
		TestEqual(TEXT("the second object's live value"), Accumulated->VarsFrames[1].Vars[0].IntValue, int64(0));
		TestEqual(TEXT("which reads false"), Accumulated->VarsFrames[1].Vars[0].Value, FString(TEXT("false")));
	}
	TestEqual(TEXT("the particle was looked up once"), ParticleLookups, 1);
	TestEqual(TEXT("two frames emitted"), Stats.PredictsVarFramesEmitted, 2);
	TestEqual(TEXT("none unmapped"), Stats.PredictsVarObjectsUnmapped, 0);

	/** A source with no particle: each frame with vars is counted, none filed. */
	FTestRecordTargets Unmapped;
	FCadenceVDStats UnmappedStats;
	Private::FilePredictsVarsOfSource(Unmapped.Targets, Source, *GetTransientPackage(), Resolver, []() { return Private::FRecordParticleIds(); }, FrameFields, nullptr, UnmappedStats);
	TestEqual(TEXT("an entity without a particle counts one unmapped frame per object with vars"), UnmappedStats.PredictsVarObjectsUnmapped, 2);
	TestEqual(TEXT("and emits none"), UnmappedStats.PredictsVarFramesEmitted, 0);
	TestTrue(TEXT("and files nothing"), Unmapped.Pending.IsEmpty() && Unmapped.GameThreadFrame.IsEmpty());

	/** A source none of whose objects has vars never looks for a particle. */
	ParticleLookups = 0;
	const FRelatedObjectsTestSource NoVarsSource({ GetTransientPackage() });
	FTestRecordTargets Empty;
	FCadenceVDStats EmptyStats;
	Private::FilePredictsVarsOfSource(Empty.Targets, NoVarsSource, *GetTransientPackage(), Resolver, FindParticle, FrameFields, nullptr, EmptyStats);
	TestTrue(TEXT("an object without vars files nothing"), Empty.Pending.IsEmpty());
	TestEqual(TEXT("and looks for no particle"), ParticleLookups, 0);
	TestEqual(TEXT("and counts nothing unmapped"), EmptyStats.PredictsVarObjectsUnmapped, 0);

	/** Without a resolver nothing has vars. */
	Private::FilePredictsVarsOfSource(Empty.Targets, Source, *GetTransientPackage(), FPredictsVarsResolver(), FindParticle, FrameFields, nullptr, EmptyStats);
	TestTrue(TEXT("no resolver, no frames"), Empty.Pending.IsEmpty());

	/** The tracked object is also among the related objects (an entity source's transform component is both): it files once. */
	FTestRecordTargets Twice;
	FCadenceVDStats TwiceStats;
	const FRelatedObjectsTestSource SelfSource({ ConsumingAction, PassingAction });
	Private::FilePredictsVarsOfSource(Twice.Targets, SelfSource, *ConsumingAction, Resolver, FindParticle, FrameFields, nullptr, TwiceStats);
	TestEqual(TEXT("an object that is both tracked and related files one frame, not two"), TwiceStats.PredictsVarFramesEmitted, 2);

	/** The source of a possessed entity's component still files its vars, though it files no inputs. */
	const FInputsTestSource VarsOnlySource(nullptr, /*bRecordsInputs*/ false);
	FTestRecordTargets VarsOnly;
	FCadenceVDStats VarsOnlyStats;
	Private::FilePredictsVarsOfSource(VarsOnly.Targets, VarsOnlySource, *ConsumingAction, Resolver, FindParticle, FrameFields, nullptr, VarsOnlyStats);
	TestEqual(TEXT("a source that records no inputs still files its object's vars"), VarsOnlyStats.PredictsVarFramesEmitted, 1);
	return true;
}

/** Input frames are filed once per entity, by the source that owns it: a source that only describes part of the entity files none, and does not count as unmapped. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDInputsOwnedBySourceOnlyTest, "Cadence.Unit.VD.InputsOwnedBySourceOnly",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDInputsOwnedBySourceOnlyTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD;
	using namespace UE::Cadence::VD::Test;

	APlayerState* Player = NewObject<APlayerState>(GetTransientPackage(), TEXT("PS_CadenceVDInputsOwnedBySourceOnly"));
	const FGCObjectScopeGuard PlayerGuard(Player);

	const FCadenceVDInputFrame FrameFields = MakeInputFrame(int64(10) << 6, 10, FCadenceVDFrameInfo::ResimKindForward, 0);
	int32 ParticleLookups = 0;
	const auto FindParticle = [&ParticleLookups]()
	{
		++ParticleLookups;
		return Private::FRecordParticleIds{ 7, INDEX_NONE };
	};
	const auto GetRaises = [](const APlayerState& Raiser, TArray<FCadenceVDInputRaise>& OutRaises)
	{
		OutRaises.Add(MakeRecordRaise(TEXT("IA_CadenceVDOwnedTest"), 10));
	};

	FTestRecordTargets Records;
	const Private::FAccumulator& Accumulator = Records.Pending;
	FCadenceVDStats Stats;
	const FInputsTestSource EntitySource(Player, /*bRecordsInputs*/ true);
	TestTrue(TEXT("the owning source files for its player"), Private::FileInputFrameOfSource(Records.Targets, EntitySource, *GetTransientPackage(), FrameFields, GetRaises, FindParticle, Stats) == Player);
	const Private::FAccumulated* Accumulated = Accumulator.Find(7);
	if (!TestNotNull(TEXT("under its particle"), Accumulated) || !TestEqual(TEXT("one input frame"), Accumulated->InputFrames.Num(), 1))
	{
		return false;
	}
	TestEqual(TEXT("holding the player's raise"), Accumulated->InputFrames[0].Raises.Num(), 1);
	TestEqual(TEXT("counted as emitted"), Stats.InputFramesEmitted, 1);

	/** The predicts-var source of the same possessed entity reports the same player, and must add nothing, not even an unmapped count. */
	ParticleLookups = 0;
	const FInputsTestSource VarsSource(Player, /*bRecordsInputs*/ false);
	TestTrue(TEXT("a source that does not record inputs files for nobody"), Private::FileInputFrameOfSource(Records.Targets, VarsSource, *GetTransientPackage(), FrameFields, GetRaises, FindParticle, Stats) == nullptr);
	TestEqual(TEXT("so the particle still holds the one input frame"), Accumulator.FindChecked(7).InputFrames.Num(), 1);
	TestEqual(TEXT("it looked for no particle"), ParticleLookups, 0);
	TestEqual(TEXT("emitted nothing more"), Stats.InputFramesEmitted, 1);
	TestEqual(TEXT("and counted nothing unmapped"), Stats.InputRaisesUnmapped, 0);

	/** The same source with no player files nothing either. */
	const FInputsTestSource NoPlayerSource(nullptr, /*bRecordsInputs*/ true);
	TestTrue(TEXT("a source with no driving player files for nobody"), Private::FileInputFrameOfSource(Records.Targets, NoPlayerSource, *GetTransientPackage(), FrameFields, GetRaises, FindParticle, Stats) == nullptr);
	TestEqual(TEXT("and adds nothing"), Stats.InputFramesEmitted, 1);
	return true;
}

/**
 * The viewer refuses a category of more than 256 entries when it reads a payload back, and then files none of it: a flush cuts each category to
 * its newest entries, counts the cut ones, and the payload built from what is left reads back through the serializer.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDCategoryLimitTest, "Cadence.Unit.VD.CategoryLimit",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDCategoryLimitTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD;
	using namespace UE::Cadence::VD::Test;

	constexpr int32 ParticleId = 7;
	constexpr int32 NumInputFrames = 300;
	constexpr uint64 FirstFrame = 100;
	TestEqual(TEXT("the limit is the viewer's"), MaxEntriesPerCategory, 256);

	Private::FPendingRecords Pending;
	Pending.LastFlushPhysicsStep = 5;
	FCadenceVDStats Stats;
	for (int32 FrameIndex = 0; FrameIndex < NumInputFrames; ++FrameIndex)
	{
		AccumulatePhysicsInputFrame(Pending.Accumulator, ParticleId, MakeInputFrame(int64(200) << 6, FirstFrame + FrameIndex, FCadenceVDFrameInfo::ResimKindForward, 0), Stats);
	}
	for (int32 FrameIndex = 0; FrameIndex < 10; ++FrameIndex)
	{
		AccumulatePhysicsPredictsVarsFrame(Pending.Accumulator, ParticleId, MakePredictsVarsFrame(int64(200) << 6, FirstFrame + FrameIndex, FCadenceVDFrameInfo::ResimKindForward, 1), Stats);
	}

	TArray<Chaos::VisualDebugger::FChaosVDParticleExtraData> Payloads;
	TArray<Private::FAccumulated> Flushed;
	const auto Capture = [&Payloads, &Flushed](int32 TracedParticleId, const Private::FAccumulated& Accumulated)
	{
		Flushed.Add(Accumulated);
		Payloads.Add(Private::BuildPayload(Accumulated));
	};
	TestTrue(TEXT("a moved physics step flushes"), Private::FlushRecords(Pending, 6, Stats, Capture));
	if (!TestEqual(TEXT("one payload"), Payloads.Num(), 1))
	{
		return false;
	}

	TestEqual(TEXT("the 44 oldest input frames were dropped and counted"), Stats.RecordEntriesDropped, NumInputFrames - MaxEntriesPerCategory);
	TestEqual(TEXT("the category keeps the limit"), Flushed[0].InputFrames.Num(), MaxEntriesPerCategory);
	TestEqual(TEXT("the oldest kept is the first after the dropped ones"), Flushed[0].InputFrames[0].CadenceFrameNumber, FirstFrame + (NumInputFrames - MaxEntriesPerCategory));
	TestEqual(TEXT("the newest kept is the newest"), Flushed[0].InputFrames.Last().CadenceFrameNumber, FirstFrame + NumInputFrames - 1);
	TestEqual(TEXT("a category under the limit is untouched"), Flushed[0].VarsFrames.Num(), 10);

	/** What the viewer does with it: read the payload back, which fails on a category over the limit. */
	TArray<uint8> Bytes;
	FMemoryWriter Writer(Bytes);
	Payloads[0].Serialize(Writer);
	FMemoryReader Reader(Bytes);
	Chaos::VisualDebugger::FChaosVDParticleExtraData Loaded;
	Loaded.Serialize(Reader);
	if (TestFalse(TEXT("the payload reads back without error"), Reader.IsError()) && TestEqual(TEXT("with both categories"), Loaded.Categories.Num(), 2))
	{
		TestEqual(TEXT("the inputs category has the limit's entries"), Loaded.Categories[0].Entries.Num(), MaxEntriesPerCategory);
		TestEqual(TEXT("the predicts vars category all of its entries"), Loaded.Categories[1].Entries.Num(), 10);
	}

	/** Entries at the limit kept across a stalled step are not cut, and not traced. */
	Private::FPendingRecords Stalled;
	Stalled.LastFlushPhysicsStep = 6;
	FCadenceVDStats StalledStats;
	for (int32 FrameIndex = 0; FrameIndex < MaxEntriesPerCategory; ++FrameIndex)
	{
		AccumulatePhysicsInputFrame(Stalled.Accumulator, ParticleId, MakeInputFrame(int64(201) << 6, FirstFrame + FrameIndex, FCadenceVDFrameInfo::ResimKindForward, 0), StalledStats);
	}
	Payloads.Reset();
	TestFalse(TEXT("the stalled step keeps the limit's worth"), Private::FlushRecords(Stalled, 6, StalledStats, Capture));
	TestEqual(TEXT("tracing nothing"), Payloads.Num(), 0);
	TestEqual(TEXT("and cuts nothing"), StalledStats.RecordEntriesDropped, 0);
	TestEqual(TEXT("keeping every entry"), Stalled.Accumulator.FindChecked(ParticleId).InputFrames.Num(), MaxEntriesPerCategory);
	return true;
}

/**
 * A sim-proxy raise keeps every field of the input Cadence fired, the action by name, the value as Axis3D, the processed elapsed time and the
 * enums as their values, and reads back unchanged from its payload entry.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDInputRaiseFieldsTest, "Cadence.Unit.VD.InputRaiseFields",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDInputRaiseFieldsTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD;
	using namespace UE::Cadence::VD::Test;

	UInputAction* Action = NewObject<UInputAction>(GetTransientPackage(), TEXT("IA_CadenceVDRaiseFieldsTest"));
	const FGCObjectScopeGuard ActionGuard(Action);

	FCadenceInputEntry Entry;
	Entry.Value = FInputActionValue(FVector2D(0.25, -1.0));
	Entry.TriggerEventMask = ETriggerEvent::Completed;
	Entry.ElapsedProcessedTime = 0.75f;
	Entry.ElapsedTriggeredTime = 9.0f;

	const FCadenceVDInputRaise Raise = Private::MakeRemoteInputRaise(Action, ETriggerEvent::Completed, Entry, 12, /*bResim*/ true);
	TestEqual(TEXT("ActionName"), Raise.ActionName, Action->GetName());
	TestEqual(TEXT("Value, an Axis2D entry as Axis3D"), Raise.Value, FVector(0.25, -1.0, 0.0));
	TestEqual(TEXT("TriggerEvent"), Raise.TriggerEvent, ETriggerEvent::Completed);
	TestEqual(TEXT("ElapsedTime is the processed time"), Raise.ElapsedTime, 0.75f);
	TestEqual(TEXT("Role"), Raise.Role, ECadenceVDInputRole::ClientSimProxy);
	TestEqual(TEXT("RecordedFrame is the frame key it was given"), Raise.RecordedFrame, uint64(12));
	TestTrue(TEXT("bResimulating"), Raise.bResimulating);
	TestEqual(TEXT("the entry is left as it was"), static_cast<uint8>(Entry.Value.GetValueType()), static_cast<uint8>(EInputActionValueType::Axis2D));

	Private::FAccumulator Accumulator;
	FCadenceVDStats Stats;
	FCadenceVDInputFrame Frame = MakeInputFrame(int64(12) << 6, 12, FCadenceVDFrameInfo::ResimKindResimFrame, 0);
	Frame.Raises.Add(Raise);
	AccumulatePhysicsInputFrame(Accumulator, 3, MoveTemp(Frame), Stats);
	const Chaos::VisualDebugger::FChaosVDParticleExtraData Payload = Private::BuildPayload(Accumulator.FindChecked(3));
	FCadenceVDInputFrame Decoded;
	if (TestEqual(TEXT("one entry"), Payload.Categories.Num() == 1 ? Payload.Categories[0].Entries.Num() : 0, 1)
		&& TestTrue(TEXT("which reads back whole"), DecodeInputFrame(Payload.Categories[0].Entries[0], Decoded))
		&& TestEqual(TEXT("with the one raise"), Decoded.Raises.Num(), 1))
	{
		const FCadenceVDInputRaise& RoundTrip = Decoded.Raises[0];
		TestEqual(TEXT("round trip: ActionName"), RoundTrip.ActionName, Raise.ActionName);
		TestEqual(TEXT("round trip: Value"), RoundTrip.Value, Raise.Value);
		TestEqual(TEXT("round trip: TriggerEvent"), RoundTrip.TriggerEvent, Raise.TriggerEvent);
		TestEqual(TEXT("round trip: ElapsedTime"), RoundTrip.ElapsedTime, Raise.ElapsedTime);
		TestEqual(TEXT("round trip: Role"), RoundTrip.Role, Raise.Role);
		TestEqual(TEXT("round trip: RecordedFrame"), RoundTrip.RecordedFrame, uint64(12));
		TestTrue(TEXT("round trip: bResimulating"), RoundTrip.bResimulating);
	}

	TestEqual(TEXT("a raise without an action has no action name"), Private::MakeRemoteInputRaise(nullptr, ETriggerEvent::Completed, Entry, 12, true).ActionName, FString(TEXT("None")));

	/** An action named as Verse mangles it reads as written in Verse. */
	UInputAction* MangledAction = NewObject<UInputAction>(GetTransientPackage(), TEXT("__verse_0x0BADF00D_IA_CadenceVDMangledAction"));
	const FGCObjectScopeGuard MangledActionGuard(MangledAction);
	TestEqual(TEXT("a mangled action name is demangled"), Private::MakeRemoteInputRaise(MangledAction, ETriggerEvent::Started, Entry, 12, false).ActionName, FString(TEXT("IA_CadenceVDMangledAction")));
	return true;
}

/**
 * A replay frame's ClientResim raises come from what the replay re-raised for the frame (the recorded inputs), one per input in order, resimulating
 * and recorded under the replayed frame; a forward frame and an alignment step, which re-raise nothing, ask for nothing and yield none.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDReplayRaisesFromRecordTest, "Cadence.Unit.VD.ReplayRaisesFromRecord",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDReplayRaisesFromRecordTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD;

	UInputAction* Move = NewObject<UInputAction>(GetTransientPackage(), TEXT("IA_CadenceVDReplayMoveTest"));
	const FGCObjectScopeGuard MoveGuard(Move);
	UInputAction* Jump = NewObject<UInputAction>(GetTransientPackage(), TEXT("IA_CadenceVDReplayJumpTest"));
	const FGCObjectScopeGuard JumpGuard(Jump);

	constexpr uint64 ResimulatedFrame = 37;
	TArray<uint64> AskedFrames;
	const auto ForEachRecorded = [&AskedFrames, Move, Jump](uint64 Frame, FRecordedVerseInputVisitor Visit)
	{
		AskedFrames.Add(Frame);
		if (Frame == ResimulatedFrame)
		{
			Visit(Move, FVector(0.0, 1.0, 0.0), ETriggerEvent::Triggered, 0.5f);
			Visit(Jump, FVector(1.0, 0.0, 0.0), ETriggerEvent::Started, 0.0f);
		}
	};

	TArray<FCadenceVDInputRaise> Raises;
	Private::AddResimRaises(FCadenceVDFrameInfo::ResimKindResimFrame, ResimulatedFrame, ForEachRecorded, Raises);
	if (TestEqual(TEXT("the replay asks for the record once"), AskedFrames.Num(), 1))
	{
		TestEqual(TEXT("for the replayed frame"), AskedFrames[0], ResimulatedFrame);
	}
	if (TestEqual(TEXT("two recorded inputs give two raises"), Raises.Num(), 2))
	{
		const FString ExpectedActions[] = { Move->GetName(), Jump->GetName() };
		const ETriggerEvent ExpectedEvents[] = { ETriggerEvent::Triggered, ETriggerEvent::Started };
		for (int32 Index = 0; Index < Raises.Num(); ++Index)
		{
			const FCadenceVDInputRaise& Raise = Raises[Index];
			TestEqual(FString::Printf(TEXT("raise %d: in the recorded order"), Index), Raise.ActionName, ExpectedActions[Index]);
			TestEqual(FString::Printf(TEXT("raise %d: trigger event"), Index), Raise.TriggerEvent, ExpectedEvents[Index]);
			TestEqual(FString::Printf(TEXT("raise %d: ClientResim"), Index), Raise.Role, ECadenceVDInputRole::ClientResim);
			TestTrue(FString::Printf(TEXT("raise %d: resimulating"), Index), Raise.bResimulating);
			TestEqual(FString::Printf(TEXT("raise %d: recorded under the replayed frame"), Index), Raise.RecordedFrame, ResimulatedFrame);
		}
		TestEqual(TEXT("the first raise keeps its value"), Raises[0].Value, FVector(0.0, 1.0, 0.0));
		TestEqual(TEXT("and its elapsed time"), Raises[0].ElapsedTime, 0.5f);
	}

	Raises.Reset();
	AskedFrames.Reset();
	Private::AddResimRaises(FCadenceVDFrameInfo::ResimKindForward, ResimulatedFrame, ForEachRecorded, Raises);
	TestEqual(TEXT("a forward frame yields none"), Raises.Num(), 0);
	Private::AddResimRaises(FCadenceVDFrameInfo::ResimKindAlignmentStep, ResimulatedFrame, ForEachRecorded, Raises);
	TestEqual(TEXT("an alignment step yields none"), Raises.Num(), 0);
	TestEqual(TEXT("and neither asks for the record"), AskedFrames.Num(), 0);

	Private::AddResimRaises(FCadenceVDFrameInfo::ResimKindResimFrame, ResimulatedFrame + 1, ForEachRecorded, Raises);
	TestEqual(TEXT("a replayed frame with nothing recorded yields none"), Raises.Num(), 0);
	return true;
}

/**
 * A tracked source's game-thread particle id: a source with a body is its body's particle index, and a source without one gets a synthetic id at or
 * above GameThreadSyntheticParticleBase, allocated once, so it stays the same frame after frame and when the source gains and loses a body.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDParticleIdAllocationTest, "Cadence.Unit.VD.ParticleIdAllocation",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDParticleIdAllocationTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD;

	UInputAction* First = NewObject<UInputAction>(GetTransientPackage(), TEXT("IA_CadenceVDParticleIdFirst"));
	UInputAction* Second = NewObject<UInputAction>(GetTransientPackage(), TEXT("IA_CadenceVDParticleIdSecond"));
	UInputAction* Bodied = NewObject<UInputAction>(GetTransientPackage(), TEXT("IA_CadenceVDParticleIdBodied"));
	const FGCObjectScopeGuard FirstGuard(First);
	const FGCObjectScopeGuard SecondGuard(Second);
	const FGCObjectScopeGuard BodiedGuard(Bodied);

	Private::FSourceParticles Particles;
	const int32 FirstId = Particles.FindOrAdd(*First, INDEX_NONE).ParticleId;
	const int32 SecondId = Particles.FindOrAdd(*Second, INDEX_NONE).ParticleId;
	TestTrue(TEXT("a body-less source gets a synthetic id"), FirstId >= GameThreadSyntheticParticleBase);
	TestTrue(TEXT("and so does the second"), SecondId >= GameThreadSyntheticParticleBase);
	TestNotEqual(TEXT("two body-less sources get distinct ids"), FirstId, SecondId);
	TestEqual(TEXT("the first keeps its id on the next call"), Particles.FindOrAdd(*First, INDEX_NONE).ParticleId, FirstId);
	TestEqual(TEXT("and so does the second"), Particles.FindOrAdd(*Second, INDEX_NONE).ParticleId, SecondId);

	constexpr int32 BodyParticleId = 42;
	TestEqual(TEXT("a source with a body uses its body's particle index"), Particles.FindOrAdd(*Bodied, BodyParticleId).ParticleId, BodyParticleId);
	TestEqual(TEXT("one entry per source"), Particles.Num(), 3);

	TestEqual(TEXT("a body-less source that gains a body uses the body's index"), Particles.FindOrAdd(*First, 17).ParticleId, 17);
	TestEqual(TEXT("and gets its synthetic id back when it loses it"), Particles.FindOrAdd(*First, INDEX_NONE).ParticleId, FirstId);
	TestEqual(TEXT("still one entry per source"), Particles.Num(), 3);

	const Private::FCadenceVDSourceParticle* Found = Particles.Find(*Second);
	if (TestNotNull(TEXT("an entry is found by its source object"), Found))
	{
		TestEqual(TEXT("with its id"), Found->ParticleId, SecondId);
	}
	return true;
}

/** The default boxes of body-less sources: one instance per half extent rounded to whole centimetres (at least 1), held for the cache's life. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDDefaultBoxGeometryCacheTest, "Cadence.Unit.VD.DefaultBoxGeometryCache",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDDefaultBoxGeometryCacheTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD;

	Private::FDefaultBoxGeometryCache Cache;
	TestEqual(TEXT("an empty cache owns nothing"), Cache.Num(), 0);

	const Chaos::FImplicitObject* Marker = Cache.FindOrAdd(FVector(PoseMarkerHalfExtentCm));
	if (!TestNotNull(TEXT("the pose marker box"), Marker))
	{
		return false;
	}
	TestTrue(TEXT("is a box"), Chaos::GetInnerType(Marker->GetType()) == Chaos::ImplicitObjectType::Box);
	TestEqual(TEXT("centred on the pose, PoseMarkerHalfExtentCm each way"), FVector(Marker->BoundingBox().Max()), FVector(PoseMarkerHalfExtentCm));
	TestEqual(TEXT("and below"), FVector(Marker->BoundingBox().Min()), FVector(-PoseMarkerHalfExtentCm));

	TestTrue(TEXT("extents that round to the same centimetres share the instance"), Cache.FindOrAdd(FVector(PoseMarkerHalfExtentCm + 0.3)) == Marker);
	const Chaos::FImplicitObject* Other = Cache.FindOrAdd(FVector(50.0, 25.0, 10.0));
	TestTrue(TEXT("other extents get another instance"), Other != nullptr && Other != Marker);
	TestEqual(TEXT("two boxes owned"), Cache.Num(), 2);

	const Chaos::FImplicitObject* Flat = Cache.FindOrAdd(FVector(0.0, 0.2, 30.0));
	if (TestNotNull(TEXT("a flat extent still makes a box"), Flat))
	{
		TestEqual(TEXT("at least one centimetre each way"), FVector(Flat->BoundingBox().Max()), FVector(1.0, 1.0, 30.0));
	}
	TestEqual(TEXT("three boxes owned"), Cache.Num(), 3);
	TestTrue(TEXT("the first is still the same instance"), Cache.FindOrAdd(FVector(PoseMarkerHalfExtentCm)) == Marker);
	return true;
}

/**
 * Game-thread-keyed records: each game-thread frame traces one payload per game-thread particle holding that frame's entries only, so a body-less
 * entity is filed every frame and counts as unmapped nowhere; an entity with a physics particle is filed on both, its physics payload still
 * batched until a physics step moves.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDGameThreadKeyEmissionTest, "Cadence.Unit.VD.GameThreadKeyEmission",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDGameThreadKeyEmissionTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD;
	using namespace UE::Cadence::VD::Test;

	APlayerState* Player = NewObject<APlayerState>(GetTransientPackage(), TEXT("PS_CadenceVDGameThreadKeyEmission"));
	const FGCObjectScopeGuard PlayerGuard(Player);
	const FInputsTestSource EntitySource(Player, /*bRecordsInputs*/ true);
	const FString Press(TEXT("IA_CadenceVDGameThreadKeyPress"));
	const auto GetRaises = [Press](const APlayerState& Raiser, TArray<FCadenceVDInputRaise>& OutRaises)
	{
		OutRaises.Add(MakeRecordRaise(Press, 0));
	};

	TArray<TPair<int32, Private::FAccumulated>> Traced;
	const auto Capture = [&Traced](int32 TracedParticleId, const Private::FAccumulated& Accumulated)
	{
		Traced.Emplace(TracedParticleId, Accumulated);
	};

	/** A body-less entity: a synthetic game-thread particle and no physics particle. */
	constexpr int32 SyntheticId = GameThreadSyntheticParticleBase + 3;
	const auto BodylessIds = []() { return Private::FRecordParticleIds{ INDEX_NONE, SyntheticId }; };
	FTestRecordTargets Bodyless;
	FCadenceVDStats Stats;
	const uint64 Frames[] = { 40, 41 };
	const uint8 Kinds[] = { FCadenceVDFrameInfo::ResimKindForward, FCadenceVDFrameInfo::ResimKindResimFrame };
	for (int32 FrameIndex = 0; FrameIndex < 2; ++FrameIndex)
	{
		Traced.Reset();
		Private::FileInputFrameOfSource(Bodyless.Targets, EntitySource, *GetTransientPackage(), MakeInputFrame(int64(500 + FrameIndex) << 6, Frames[FrameIndex], Kinds[FrameIndex], 0), GetRaises, BodylessIds, Stats);
		Private::TraceGameThreadFrameRecords(Bodyless.GameThreadFrame, Stats, Capture);
		if (!TestEqual(FString::Printf(TEXT("frame %d: one game-thread payload"), FrameIndex), Traced.Num(), 1))
		{
			return false;
		}
		TestEqual(FString::Printf(TEXT("frame %d: under the synthetic particle"), FrameIndex), Traced[0].Key, SyntheticId);
		if (TestEqual(FString::Printf(TEXT("frame %d: holding that frame's entry only"), FrameIndex), Traced[0].Value.InputFrames.Num(), 1))
		{
			const FCadenceVDInputFrame& Entry = Traced[0].Value.InputFrames[0];
			TestEqual(FString::Printf(TEXT("frame %d: the frame's number"), FrameIndex), Entry.CadenceFrameNumber, Frames[FrameIndex]);
			TestEqual(FString::Printf(TEXT("frame %d: the frame's kind"), FrameIndex), Entry.ResimKind, static_cast<ECadenceVDResimKind>(Kinds[FrameIndex]));
			TestEqual(FString::Printf(TEXT("frame %d: the player's raise"), FrameIndex), Entry.Raises.Num(), 1);
		}
		TestTrue(FString::Printf(TEXT("frame %d: the game-thread frame's records are emptied"), FrameIndex), Bodyless.GameThreadFrame.IsEmpty());
		TestEqual(FString::Printf(TEXT("frame %d: one category"), FrameIndex), Private::BuildPayload(Traced[0].Value).Categories.Num(), 1);
	}
	TestEqual(TEXT("a body-less entity's raises are not unmapped"), Stats.InputRaisesUnmapped, 0);
	TestEqual(TEXT("both frames traced on the game thread"), Stats.InputFramesTracedOnGameThread, 2);
	TestEqual(TEXT("none filed under a physics particle"), Stats.InputFramesEmitted, 0);
	TestTrue(TEXT("and nothing pends a physics flush"), Bodyless.Pending.IsEmpty());

	/** A body-less entity's vars, one frame of two objects: one payload with both. */
	Traced.Reset();
	Private::AccumulatePredictsVarsFrame(Bodyless.Targets, BodylessIds(), MakePredictsVarsFrame(int64(502) << 6, 42, FCadenceVDFrameInfo::ResimKindForward, 1), Stats);
	Private::AccumulatePredictsVarsFrame(Bodyless.Targets, BodylessIds(), MakePredictsVarsFrame(int64(502) << 6, 42, FCadenceVDFrameInfo::ResimKindForward, 2), Stats);
	Private::TraceGameThreadFrameRecords(Bodyless.GameThreadFrame, Stats, Capture);
	if (TestEqual(TEXT("the vars frame traces one game-thread payload"), Traced.Num(), 1))
	{
		TestEqual(TEXT("holding a vars frame per object"), Traced[0].Value.VarsFrames.Num(), 2);
	}
	TestEqual(TEXT("vars of a body-less entity are not unmapped"), Stats.PredictsVarObjectsUnmapped, 0);
	TestEqual(TEXT("both vars frames traced on the game thread"), Stats.PredictsVarFramesTracedOnGameThread, 2);
	TestEqual(TEXT("none filed under a physics particle"), Stats.PredictsVarFramesEmitted, 0);

	/** An entity with a physics particle: its body's index is its game-thread particle too. */
	constexpr int32 BodyId = 7;
	const auto BodiedIds = []() { return Private::FRecordParticleIds{ BodyId, BodyId }; };
	Private::FPendingRecords Pending;
	Pending.LastFlushPhysicsStep = 5;
	Private::FAccumulator BodiedGameThreadFrame;
	Private::FRecordTargets BodiedTargets{ Pending.Accumulator, BodiedGameThreadFrame };
	FCadenceVDStats BodiedStats;
	for (int32 FrameIndex = 0; FrameIndex < 2; ++FrameIndex)
	{
		Traced.Reset();
		Private::FileInputFrameOfSource(BodiedTargets, EntitySource, *GetTransientPackage(), MakeInputFrame(int64(600 + FrameIndex) << 6, Frames[FrameIndex], Kinds[FrameIndex], 0), GetRaises, BodiedIds, BodiedStats);
		Private::TraceGameThreadFrameRecords(BodiedGameThreadFrame, BodiedStats, Capture);
		if (TestEqual(FString::Printf(TEXT("bodied frame %d: one game-thread payload at once"), FrameIndex), Traced.Num(), 1))
		{
			TestEqual(FString::Printf(TEXT("bodied frame %d: under the body's index"), FrameIndex), Traced[0].Key, BodyId);
			TestEqual(FString::Printf(TEXT("bodied frame %d: with that frame's entry"), FrameIndex), Traced[0].Value.InputFrames.Num(), 1);
		}
		TestFalse(FString::Printf(TEXT("bodied frame %d: the physics payload waits in the same physics step"), FrameIndex), Private::FlushRecords(Pending, 5, BodiedStats, Capture));
	}
	Traced.Reset();
	TestTrue(TEXT("a moved physics step flushes the physics payload"), Private::FlushRecords(Pending, 6, BodiedStats, Capture));
	if (TestEqual(TEXT("one physics payload"), Traced.Num(), 1))
	{
		TestEqual(TEXT("under the body's particle"), Traced[0].Key, BodyId);
		TestEqual(TEXT("batching both frames"), Traced[0].Value.InputFrames.Num(), 2);
	}
	TestEqual(TEXT("two entries under the physics particle"), BodiedStats.InputFramesEmitted, 2);
	TestEqual(TEXT("two on the game thread"), BodiedStats.InputFramesTracedOnGameThread, 2);
	TestEqual(TEXT("none unmapped"), BodiedStats.InputRaisesUnmapped, 0);

	/** No particle on either track: the raises are unmapped and nothing is traced. */
	FTestRecordTargets Nowhere;
	FCadenceVDStats NowhereStats;
	Traced.Reset();
	Private::FileInputFrameOfSource(Nowhere.Targets, EntitySource, *GetTransientPackage(), MakeInputFrame(int64(700) << 6, 50, FCadenceVDFrameInfo::ResimKindForward, 0), GetRaises, []() { return Private::FRecordParticleIds(); }, NowhereStats);
	Private::TraceGameThreadFrameRecords(Nowhere.GameThreadFrame, NowhereStats, Capture);
	TestEqual(TEXT("a source with no particle anywhere traces nothing"), Traced.Num(), 0);
	TestEqual(TEXT("and its raise is unmapped"), NowhereStats.InputRaisesUnmapped, 1);
	TestTrue(TEXT("and nothing pends"), Nowhere.Pending.IsEmpty());
	return true;
}

/**
 * A source without a pose that describes part of another tracked object (a client's <predicts> vars source of an entity's component) files under
 * that object's game-thread particle when the frame traced it, before any body index; without an owner, a body or a traced particle it files
 * nothing and counts as unmapped.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDVarsUnderOwnerParticleTest, "Cadence.Unit.VD.VarsUnderOwnerParticle",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDVarsUnderOwnerParticleTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD;
	using namespace UE::Cadence::VD::Test;

	/** Stand-ins: the entity's transform component, which the entity source is keyed on, and a component of the entity that holds a var. */
	UInputAction* EntityTransform = NewObject<UInputAction>(GetTransientPackage(), TEXT("IA_CadenceVDOwnerEntityTransform"));
	UInputAction* VarsComponent = NewObject<UInputAction>(GetTransientPackage(), TEXT("IA_CadenceVDOwnerVarsComponent"));
	const FGCObjectScopeGuard EntityTransformGuard(EntityTransform);
	const FGCObjectScopeGuard VarsComponentGuard(VarsComponent);
	const FBoolProperty* ConsumeProperty = FindFProperty<FBoolProperty>(UInputAction::StaticClass(), TEXT("bConsumeInput"));
	if (!TestNotNull(TEXT("the stand-in var exists"), ConsumeProperty))
	{
		return false;
	}
	const FPredictsVarsResolver Resolver = [ConsumeProperty, VarsComponent](const UObject& Object, TArray<const FProperty*>& OutVars)
	{
		if (&Object == VarsComponent)
		{
			OutVars.Add(ConsumeProperty);
		}
	};

	/** The entity source's particle, traced in frame 7: body-less, so a synthetic id. */
	constexpr uint64 FrameSerial = 7;
	Private::FSourceParticles Particles;
	Private::FCadenceVDSourceParticle& EntityParticle = Particles.FindOrAdd(*EntityTransform, INDEX_NONE);
	EntityParticle.TracedFrameSerial = FrameSerial;
	const int32 EntityParticleId = EntityParticle.ParticleId;
	TSet<int32> TracedParticleIds = { EntityParticleId };

	int32 BodyLookups = 0;
	const auto NoBody = [&BodyLookups]()
	{
		++BodyLookups;
		return static_cast<int32>(INDEX_NONE);
	};

	const FOwnedVarsTestSource VarsSource(EntityTransform);
	TestEqual(TEXT("a vars source resolves to its owner's particle"), Private::ResolveGameThreadParticleId(Particles, FrameSerial, TracedParticleIds, VarsSource, *VarsComponent, NoBody), EntityParticleId);
	TestEqual(TEXT("without looking for a body"), BodyLookups, 0);
	TestEqual(TEXT("an owner traced in an earlier frame does not count"), Private::ResolveGameThreadParticleId(Particles, FrameSerial + 1, TracedParticleIds, VarsSource, *VarsComponent, NoBody), static_cast<int32>(INDEX_NONE));
	TestEqual(TEXT("and then the body is looked for"), BodyLookups, 1);

	const FOwnedVarsTestSource OrphanSource(nullptr);
	TestEqual(TEXT("a source with no owner, body or particle resolves to none"), Private::ResolveGameThreadParticleId(Particles, FrameSerial, TracedParticleIds, OrphanSource, *VarsComponent, NoBody), static_cast<int32>(INDEX_NONE));
	TracedParticleIds.Add(42);
	TestEqual(TEXT("a source with no owner falls to a body this frame traced"), Private::ResolveGameThreadParticleId(Particles, FrameSerial, TracedParticleIds, OrphanSource, *VarsComponent, []() { return 42; }), 42);
	TestEqual(TEXT("but not to one it did not"), Private::ResolveGameThreadParticleId(Particles, FrameSerial, TracedParticleIds, OrphanSource, *VarsComponent, []() { return 43; }), static_cast<int32>(INDEX_NONE));
	TestEqual(TEXT("the entity source itself resolves to its own particle"), Private::ResolveGameThreadParticleId(Particles, FrameSerial, TracedParticleIds, OrphanSource, *EntityTransform, NoBody), EntityParticleId);

	FCadenceVDPredictsVarsFrame FrameFields = MakePredictsVarsFrame(int64(800) << 6, 80, FCadenceVDFrameInfo::ResimKindResimFrame, 0);
	FrameFields.bFromStateCache = false;
	TArray<TPair<int32, Private::FAccumulated>> Traced;
	const auto Capture = [&Traced](int32 TracedParticleId, const Private::FAccumulated& Accumulated)
	{
		Traced.Emplace(TracedParticleId, Accumulated);
	};

	/** The vars source files its component's vars under the entity's game-thread particle, with no physics particle. */
	FTestRecordTargets Owned;
	FCadenceVDStats OwnedStats;
	const auto OwnedIds = [&Particles, &TracedParticleIds, &VarsSource, VarsComponent, &NoBody]()
	{
		return Private::FRecordParticleIds{ INDEX_NONE, Private::ResolveGameThreadParticleId(Particles, FrameSerial, TracedParticleIds, VarsSource, *VarsComponent, NoBody) };
	};
	Private::FilePredictsVarsOfSource(Owned.Targets, VarsSource, *VarsComponent, Resolver, OwnedIds, FrameFields, nullptr, OwnedStats);
	Private::TraceGameThreadFrameRecords(Owned.GameThreadFrame, OwnedStats, Capture);
	if (TestEqual(TEXT("one game-thread payload"), Traced.Num(), 1))
	{
		TestEqual(TEXT("under the entity's particle"), Traced[0].Key, EntityParticleId);
		if (TestEqual(TEXT("holding the component's vars frame"), Traced[0].Value.VarsFrames.Num(), 1))
		{
			TestEqual(TEXT("named for the component"), Traced[0].Value.VarsFrames[0].ObjectName, VarsComponent->GetName());
			TestEqual(TEXT("of the replayed frame"), Traced[0].Value.VarsFrames[0].ResimKind, ECadenceVDResimKind::ResimFrame);
		}
	}
	TestEqual(TEXT("traced on the game thread"), OwnedStats.PredictsVarFramesTracedOnGameThread, 1);
	TestEqual(TEXT("not unmapped"), OwnedStats.PredictsVarObjectsUnmapped, 0);
	TestTrue(TEXT("and nothing pends a physics flush"), Owned.Pending.IsEmpty());

	/** Without an owner the same vars have nowhere to go. */
	Traced.Reset();
	FTestRecordTargets Orphan;
	FCadenceVDStats OrphanStats;
	const auto OrphanIds = [&Particles, &TracedParticleIds, &OrphanSource, VarsComponent, &NoBody]()
	{
		return Private::FRecordParticleIds{ INDEX_NONE, Private::ResolveGameThreadParticleId(Particles, FrameSerial, TracedParticleIds, OrphanSource, *VarsComponent, NoBody) };
	};
	Private::FilePredictsVarsOfSource(Orphan.Targets, OrphanSource, *VarsComponent, Resolver, OrphanIds, FrameFields, nullptr, OrphanStats);
	Private::TraceGameThreadFrameRecords(Orphan.GameThreadFrame, OrphanStats, Capture);
	TestEqual(TEXT("a vars source with no owner particle traces nothing"), Traced.Num(), 0);
	TestEqual(TEXT("and counts its object unmapped"), OrphanStats.PredictsVarObjectsUnmapped, 1);
	TestTrue(TEXT("and files nothing"), Orphan.Pending.IsEmpty() && Orphan.GameThreadFrame.IsEmpty());
	return true;
}

/**
 * A raise carries where in the physics step it took effect and how it was raised: each kind and its fraction read back from a payload entry, and a
 * raise written before the two fields existed reads as Whole at 0. A sim-proxy raise is Whole at the forwarded entry's fraction; a server raise
 * takes the fraction and kind of the owner raise Cadence is making, or Whole at 0 when Cadence is not raising it.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDInputRaiseStepFractionAndKindTest, "Cadence.Unit.VD.InputRaiseStepFractionAndKind",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDInputRaiseStepFractionAndKindTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD;
	using namespace UE::Cadence::VD::Test;

	const ECadenceVDInputRaiseKind Kinds[] = { ECadenceVDInputRaiseKind::Whole, ECadenceVDInputRaiseKind::Part, ECadenceVDInputRaiseKind::WeightedMean, ECadenceVDInputRaiseKind::FrameEndLevel };
	const float Fractions[] = { 0.0f, 0.25f, 0.5f, 0.875f };
	constexpr int32 NumKinds = UE_ARRAY_COUNT(Kinds);
	TestEqual(TEXT("a raise is Whole until a kind is filled in"), FCadenceVDInputRaise().Kind, ECadenceVDInputRaiseKind::Whole);
	TestEqual(TEXT("and at fraction 0"), FCadenceVDInputRaise().StepFraction, 0.0f);

	FCadenceVDInputFrame Frame = MakeInputFrame(int64(30) << 6, 30, FCadenceVDFrameInfo::ResimKindForward, 0);
	for (int32 Index = 0; Index < NumKinds; ++Index)
	{
		FCadenceVDInputRaise Raise = MakeRecordRaise(TEXT("IA_CadenceVDRaiseKindTest"), 30);
		Raise.Role = ECadenceVDInputRole::Server;
		Raise.StepFraction = Fractions[Index];
		Raise.Kind = Kinds[Index];
		Frame.Raises.Add(Raise);
	}

	Private::FAccumulator Accumulator;
	FCadenceVDStats Stats;
	AccumulatePhysicsInputFrame(Accumulator, 5, MoveTemp(Frame), Stats);
	const Chaos::VisualDebugger::FChaosVDParticleExtraData Payload = Private::BuildPayload(Accumulator.FindChecked(5));
	FCadenceVDInputFrame Decoded;
	if (TestEqual(TEXT("one entry"), Payload.Categories.Num() == 1 ? Payload.Categories[0].Entries.Num() : 0, 1)
		&& TestTrue(TEXT("which reads back whole"), DecodeInputFrame(Payload.Categories[0].Entries[0], Decoded))
		&& TestEqual(TEXT("with a raise of each kind"), Decoded.Raises.Num(), NumKinds))
	{
		for (int32 Index = 0; Index < NumKinds; ++Index)
		{
			TestEqual(FString::Printf(TEXT("raise %d: StepFraction"), Index), Decoded.Raises[Index].StepFraction, Fractions[Index]);
			TestEqual(FString::Printf(TEXT("raise %d: Kind"), Index), Decoded.Raises[Index].Kind, Kinds[Index]);
		}
	}

	/**
	 * A record carries a hash of its struct's fields, so one from a build before the two fields doesn't read back and the viewer skips it. A
	 * record whose hash doesn't match stands in for it.
	 */
	FCadenceVDInputFrame Single = MakeInputFrame(int64(31) << 6, 31, FCadenceVDFrameInfo::ResimKindForward, 0);
	FCadenceVDInputRaise FrameEnd = MakeRecordRaise(TEXT("IA_CadenceVDRaiseKindTest"), 31);
	FrameEnd.StepFraction = 0.75f;
	FrameEnd.Kind = ECadenceVDInputRaiseKind::FrameEndLevel;
	Single.Raises.Add(FrameEnd);
	Private::FAccumulator SingleAccumulator;
	AccumulatePhysicsInputFrame(SingleAccumulator, 6, FCadenceVDInputFrame(Single), Stats);
	const Chaos::VisualDebugger::FChaosVDParticleExtraData SinglePayload = Private::BuildPayload(SingleAccumulator.FindChecked(6));
	if (!TestEqual(TEXT("the one-raise record files as one entry"), SinglePayload.Categories.Num() == 1 ? SinglePayload.Categories[0].Entries.Num() : 0, 1))
	{
		return false;
	}
	FCadenceVDInputFrame SingleDecoded;
	if (TestTrue(TEXT("the one-raise record reads back whole"), DecodeInputFrame(SinglePayload.Categories[0].Entries[0], SingleDecoded))
		&& TestEqual(TEXT("with its raise"), SingleDecoded.Raises.Num(), 1))
	{
		TestEqual(TEXT("the raise keeps its kind"), SingleDecoded.Raises[0].Kind, ECadenceVDInputRaiseKind::FrameEndLevel);
		TestEqual(TEXT("and its fraction"), SingleDecoded.Raises[0].StepFraction, 0.75f);
	}
	TArray<uint8> OldBytes = SinglePayload.Categories[0].Entries[0].Bytes;
	OldBytes[0] ^= 0xFF;
	FCadenceVDInputFrame OldDecoded;
	TestFalse(TEXT("an old record doesn't read back"), DecodeRecord(OldBytes, OldDecoded));

	/** A sim-proxy raise is the forwarded entry as the server raised it, whole, where the entry says it took effect. */
	FCadenceInputEntry Forwarded;
	Forwarded.Value = FInputActionValue(1.0f);
	Forwarded.TriggerEventMask = ETriggerEvent::Triggered;
	Forwarded.SubStepFraction = 0.625f;
	const FCadenceVDInputRaise Proxy = Private::MakeRemoteInputRaise(nullptr, ETriggerEvent::Triggered, Forwarded, 12, /*bResim*/ false);
	TestEqual(TEXT("a sim-proxy raise takes the entry's fraction"), Proxy.StepFraction, 0.625f);
	TestEqual(TEXT("and is Whole"), Proxy.Kind, ECadenceVDInputRaiseKind::Whole);

	/** A server raise Cadence is not making, the RPC's or the frame tick's, carries no fraction. */
	const FCadenceVDInputRaise Unscheduled = Private::MakeServerInputRaise(nullptr, FVector(1.0, 0.0, 0.0), ETriggerEvent::Triggered, 0.5f, 40, nullptr);
	TestEqual(TEXT("an unscheduled server raise is Server"), Unscheduled.Role, ECadenceVDInputRole::Server);
	TestEqual(TEXT("and Whole"), Unscheduled.Kind, ECadenceVDInputRaiseKind::Whole);
	TestEqual(TEXT("at fraction 0"), Unscheduled.StepFraction, 0.0f);
	TestEqual(TEXT("under the frame key it was given"), Unscheduled.RecordedFrame, uint64(40));

	/** One Cadence is making carries its fraction and kind, kind for kind; a fraction outside the step is held to it. */
	const ECadenceOwnerInputRaiseKind OwnerKinds[] = { ECadenceOwnerInputRaiseKind::Whole, ECadenceOwnerInputRaiseKind::Part, ECadenceOwnerInputRaiseKind::WeightedMean, ECadenceOwnerInputRaiseKind::FrameEndLevel };
	for (int32 Index = 0; Index < NumKinds; ++Index)
	{
		FCadenceOwnerInputRaise OwnerRaise;
		OwnerRaise.StepFraction = Fractions[Index];
		OwnerRaise.Kind = OwnerKinds[Index];
		const FCadenceVDInputRaise Scheduled = Private::MakeServerInputRaise(nullptr, FVector::ZeroVector, ETriggerEvent::Triggered, 0.0f, 41, &OwnerRaise);
		TestEqual(FString::Printf(TEXT("owner raise %d: Kind"), Index), Scheduled.Kind, Kinds[Index]);
		TestEqual(FString::Printf(TEXT("owner raise %d: StepFraction"), Index), Scheduled.StepFraction, Fractions[Index]);
		TestEqual(FString::Printf(TEXT("owner raise %d: Server"), Index), Scheduled.Role, ECadenceVDInputRole::Server);
	}
	FCadenceOwnerInputRaise Beyond;
	Beyond.StepFraction = 1.5f;
	Beyond.Kind = ECadenceOwnerInputRaiseKind::Part;
	TestEqual(TEXT("a fraction past the step is held to 1"), Private::MakeServerInputRaise(nullptr, FVector::ZeroVector, ETriggerEvent::Triggered, 0.0f, 41, &Beyond).StepFraction, 1.0f);
	return true;
}

/** The per-role counter moves once for each raise a frame records, under the raise's role, as InputRaisesBuffered does; filing the frame counts none again. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDInputRaisesByRoleTest, "Cadence.Unit.VD.InputRaisesByRole",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDInputRaisesByRoleTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD;
	using namespace UE::Cadence::VD::Test;

	const ECadenceVDInputRole Roles[] = { ECadenceVDInputRole::ClientLocal, ECadenceVDInputRole::ClientResim, ECadenceVDInputRole::ClientSimProxy, ECadenceVDInputRole::Server };
	const int32 Counts[] = { 1, 2, 3, 4 };
	constexpr int32 NumRoles = UE_ARRAY_COUNT(Roles);
	FCadenceVDStats Stats;
	static_assert(UE_ARRAY_COUNT(FCadenceVDStats::InputRaisesByRole) == UE_ARRAY_COUNT(Roles), "a counter per role");
	for (int32 Index = 0; Index < NumRoles; ++Index)
	{
		TestEqual(FString::Printf(TEXT("role %d starts at 0"), Index), Stats.InputRaisesByRole[Index], uint64(0));
	}

	FCadenceVDInputFrame Frame = MakeInputFrame(int64(50) << 6, 50, FCadenceVDFrameInfo::ResimKindForward, 0);
	for (int32 Index = 0; Index < NumRoles; ++Index)
	{
		for (int32 Count = 0; Count < Counts[Index]; ++Count)
		{
			FCadenceVDInputRaise Raise = MakeRecordRaise(TEXT("IA_CadenceVDRoleCountTest"), 50);
			Raise.Role = Roles[Index];
			Private::CountRecordedRaise(Raise, Stats);
			Frame.Raises.Add(Raise);
		}
	}
	for (int32 Index = 0; Index < NumRoles; ++Index)
	{
		TestEqual(FString::Printf(TEXT("role %d: once per raise"), Index), Stats.InputRaisesByRole[Index], uint64(Counts[Index]));
	}
	TestEqual(TEXT("each raise is buffered once"), Stats.InputRaisesBuffered, 10);

	/** Filed under both of a source's particles, the frame's raises are still the ones counted. */
	FTestRecordTargets Records;
	Private::AccumulateInputFrame(Records.Targets, Private::FRecordParticleIds{ 8, GameThreadSyntheticParticleBase + 8 }, MoveTemp(Frame), Stats);
	TestEqual(TEXT("the frame filed"), Stats.InputFramesEmitted, 1);
	for (int32 Index = 0; Index < NumRoles; ++Index)
	{
		TestEqual(FString::Printf(TEXT("role %d: not counted again by filing"), Index), Stats.InputRaisesByRole[Index], uint64(Counts[Index]));
	}
	TestEqual(TEXT("nor buffered again"), Stats.InputRaisesBuffered, 10);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_CHAOS_VISUAL_DEBUGGER
