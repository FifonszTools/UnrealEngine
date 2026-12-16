// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Cadence/CadenceVisualDebugger.h"

#if WITH_CHAOS_VISUAL_DEBUGGER

#include "Cadence/CadenceInputSubsystem.h"
#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "CadenceMemory.h"
#include "Cadence/CadenceVisualDebuggerPrivate.h"
#include "Chaos/ChaosMarshallingManager.h"
#include "ChaosVisualDebugger/ChaosVDOptionalDataChannel.h"
#include "ChaosVisualDebugger/ChaosVDParticleExtraData.h"
#include "ChaosVisualDebugger/ChaosVDTraceMacros.h"
#include "ChaosVisualDebugger/ChaosVisualDebuggerTrace.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Delegates/Delegate.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/PlayerState.h"
#include "HAL/UnrealMemory.h"
#include "InputAction.h"
#include "InputActionValue.h"
#include "InputTriggers.h"
#include "Internationalization/Internationalization.h"
#include "Internationalization/Text.h"
#include "Misc/AssertionMacros.h"
#include "Misc/Char.h"
#include "Misc/Optional.h"
#include "Misc/ScopeExit.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/EnumProperty.h"
#include "UObject/ObjectKey.h"
#include "UObject/PropertyOptional.h"
#include "UObject/UnrealType.h"
#include "UObject/WeakObjectPtr.h"
#include "VerseInputReplicatedDataComponent.h"
#include "VerseVM/VVMVerseStruct.h"

#define LOCTEXT_NAMESPACE "CadenceVDRecords"

namespace UE::Cadence::VD
{
	/** By hand rather than CVD_DEFINE_OPTIONAL_DATA_CHANNEL, as CadenceGameThread: the macro calls the deprecated CreateDataChannel. */
	TSharedPtr<Chaos::VisualDebugger::FChaosVDOptionalDataChannel> CVDDC_CadenceInputs = Chaos::VisualDebugger::CreateDataChannelShared(
		FName("CadenceInputs"),
		MakeShared<FText>(LOCTEXT("CadenceInputsChannelName", "Cadence Inputs")),
		EChaosVDDataChannelInitializationFlags::CanChangeEnabledState);

	TSharedPtr<Chaos::VisualDebugger::FChaosVDOptionalDataChannel> CVDDC_CadencePredictsVars = Chaos::VisualDebugger::CreateDataChannelShared(
		FName("CadencePredictsVars"),
		MakeShared<FText>(LOCTEXT("CadencePredictsVarsChannelName", "Cadence Predicts Vars")),
		EChaosVDDataChannelInitializationFlags::CanChangeEnabledState);

	static_assert(static_cast<uint8>(ECadenceOwnerInputRaiseKind::Whole) == static_cast<uint8>(ECadenceVDInputRaiseKind::Whole), "ECadenceVDInputRaiseKind must match ECadenceOwnerInputRaiseKind");
	static_assert(static_cast<uint8>(ECadenceOwnerInputRaiseKind::Part) == static_cast<uint8>(ECadenceVDInputRaiseKind::Part), "ECadenceVDInputRaiseKind must match ECadenceOwnerInputRaiseKind");
	static_assert(static_cast<uint8>(ECadenceOwnerInputRaiseKind::WeightedMean) == static_cast<uint8>(ECadenceVDInputRaiseKind::WeightedMean), "ECadenceVDInputRaiseKind must match ECadenceOwnerInputRaiseKind");
	static_assert(static_cast<uint8>(ECadenceOwnerInputRaiseKind::FrameEndLevel) == static_cast<uint8>(ECadenceVDInputRaiseKind::FrameEndLevel), "ECadenceVDInputRaiseKind must match ECadenceOwnerInputRaiseKind");
	static_assert(static_cast<int32>(UE_ARRAY_COUNT(FCadenceVDStats::InputRaisesByRole)) == static_cast<int32>(ECadenceVDInputRole::Server) + 1, "FCadenceVDStats::InputRaisesByRole needs a counter per ECadenceVDInputRole");

	namespace Private
	{
		/** A raise buffered in the open game-thread frame, with the player whose driven entities it is filed under. */
		struct FBufferedRaise
		{
			TWeakObjectPtr<const APlayerState> Player;
			FCadenceVDInputRaise Raise;
		};

		struct FWorldRecords
		{
			/** The open game-thread frame's raises, in the order they arrived; frames do not nest, so one buffer is enough. */
			TArray<FBufferedRaise> FrameRaises;

			/** The physics-keyed records since the last flush. */
			FPendingRecords Pending;

			/** The closing game-thread frame's game-thread-keyed records, traced and emptied before it closes. */
			FAccumulator GameThreadFrame;

			/** The world's raise sources are bound (see UnbindRecords): the process-wide VerseInput delegates, and on a client its input subsystem's. */
			bool bRaiseSourcesBound = false;
			TWeakObjectPtr<UCadenceInputSubsystem> BoundInputSubsystem;
			FDelegateHandle RemoteInputFiredHandle;
		};

		static FDelegateHandle GServerInputRaisedHandle;
		static FDelegateHandle GClientInputExecutedHandle;

		/** Worlds with their raise sources bound; the process-wide VerseInput delegates are bound while it is above 0. */
		static int32 GRaiseSourcesBoundWorlds = 0;

		static void UnbindRaiseSources(FWorldRecords& Records);

		/** Game thread only; an entry exists only for a world whose game-thread frames closed while the records were on. */
		static TMap<TObjectKey<UWorld>, FWorldRecords>& GetWorldRecords()
		{
			static TMap<TObjectKey<UWorld>, FWorldRecords> WorldRecords;
			return WorldRecords;
		}

		static FWorldRecords* FindWorldRecords(const UWorld& World)
		{
			check(IsInGameThread());
			return GetWorldRecords().Find(TObjectKey<UWorld>(&World));
		}

		static FWorldRecords& FindOrAddWorldRecords(const UWorld& World)
		{
			if (FWorldRecords* Found = FindWorldRecords(World))
			{
				return *Found;
			}

			/** A destroyed world's records only hold memory; drop those while a new one is added, which is rare. */
			TMap<TObjectKey<UWorld>, FWorldRecords>& WorldRecords = GetWorldRecords();
			for (TMap<TObjectKey<UWorld>, FWorldRecords>::TIterator It = WorldRecords.CreateIterator(); It; ++It)
			{
				if (It.Key().ResolveObjectPtr() == nullptr)
				{
					UnbindRaiseSources(It.Value());
					It.RemoveCurrent();
				}
			}
			return WorldRecords.Add(TObjectKey<UWorld>(&World));
		}

		static FName GetInputsChannelId()
		{
			return CVDDC_CadenceInputs->GetId();
		}

		static FName GetInputsCategoryName()
		{
			static const FName CategoryName(TEXT("Cadence Inputs"));
			return CategoryName;
		}

		static FName GetPredictsVarsChannelId()
		{
			return CVDDC_CadencePredictsVars->GetId();
		}

		static FName GetPredictsVarsCategoryName()
		{
			static const FName CategoryName(TEXT("Cadence Predicts Vars"));
			return CategoryName;
		}

		/** The player whose input the component raises: its player state, else its controller's. */
		static const APlayerState* ResolveRaisingPlayer(const UVerseReplicatedInputDataComponent& Component)
		{
			if (const APlayerState* Player = Component.GetOwningPlayerState())
			{
				return Player;
			}
			const APlayerController* Controller = Component.GetOwningPlayerController();
			return Controller ? Controller->PlayerState.Get() : nullptr;
		}

		/** The particles a source's records are filed under: its records body's physics particle, and its game-thread particle in World's closing frame. */
		static FRecordParticleIds FindRecordParticleIds(const UWorld& World, const ICadenceStateSource& Source, const UObject& Object)
		{
			FRecordParticleIds Ids;
			Ids.PhysicsParticleId = GetBodyParticleId(FindRecordsBody(Source));
			Ids.GameThreadParticleId = GetGameThreadParticleId(World, Source, Object);
			return Ids;
		}

		/** Game thread only; the cacheable <predicts> vars of an object, supplied by the module that knows them. */
		static FPredictsVarsResolver& GetPredictsVarsResolver()
		{
			static FPredictsVarsResolver Resolver;
			return Resolver;
		}

		/** Game thread only; what a resim re-raises for a local player without UCadencePlayerInput, supplied by the module that records it. */
		static FRecordedVerseInputReader& GetRecordedVerseInputReader()
		{
			static FRecordedVerseInputReader Reader;
			return Reader;
		}

		/** OutVars is Object's cacheable vars in its blob's order, as Resolver lists them; empty without a resolver installed. */
		static void ResolvePredictsVars(const FPredictsVarsResolver& Resolver, const UObject& Object, TArray<const FProperty*>& OutVars)
		{
			OutVars.Reset();
			if (Resolver)
			{
				Resolver(Object, OutVars);
			}
		}

		FString DemangleVerseName(FName Name)
		{
			constexpr int32 PrefixLength = 10;
			constexpr int32 NumHexDigits = 8;
			constexpr int32 MangledPrefixLength = PrefixLength + NumHexDigits + 1;

			FString Result = Name.ToString();
			if (Result.Len() < MangledPrefixLength || !Result.StartsWith(TEXT("__verse_0x"), ESearchCase::CaseSensitive) || Result[MangledPrefixLength - 1] != TEXT('_'))
			{
				return Result;
			}
			for (int32 DigitIndex = PrefixLength; DigitIndex < PrefixLength + NumHexDigits; ++DigitIndex)
			{
				if (!FChar::IsHexDigit(Result[DigitIndex]))
				{
					return Result;
				}
			}
			return Result.RightChop(MangledPrefixLength);
		}

		/** The most bytes a value that is neither an option nor a struct takes in a capture: an int, a float or an FWeakObjectPtr. */
		constexpr int32 MaxCapturedValueSize = static_cast<int32>(sizeof(FWeakObjectPtr) > sizeof(int64) ? sizeof(FWeakObjectPtr) : sizeof(int64));

		/**
		 * Visits the members a capture holds of the struct StructProperty holds values of, in capture order: the rule of
		 * FCadencePredictsVarStateSource. A Verse struct's are its <predicts> members, in the order its PredictsVars lists them. A struct
		 * Predicts replicates as one native value, and a struct that is not a Verse struct, which only such a value holds, have the properties
		 * Predicts writes for the value: every one but the editor-only, the unreplicated and the transient.
		 */
		template<typename VisitType>
		static void ForEachCapturedStructMember(const FStructProperty& StructProperty, VisitType&& Visit)
		{
			const UScriptStruct* Struct = StructProperty.Struct.Get();
			const UVerseStruct* VerseStruct = Cast<UVerseStruct>(Struct);
			if (VerseStruct != nullptr && !VerseStruct->PredictsAsNativeValue())
			{
				for (const TPair<FAnsiString, FName>& PredictsVar : VerseStruct->PredictsVars)
				{
					if (const FProperty* Member = VerseStruct->FindPropertyByName(PredictsVar.Value))
					{
						Visit(*Member);
					}
				}
				return;
			}

			for (TFieldIterator<FProperty> It(Struct); It; ++It)
			{
				if (!It->HasAnyPropertyFlags(CPF_EditorOnly | CPF_RepSkip | CPF_Transient))
				{
					Visit(**It);
				}
			}
		}

		/** Bytes one var takes in a state cache blob: the capture rule of FCadencePredictsVarStateSource, which bool bitfields need (a bool is one byte), which holds an object reference as an FWeakObjectPtr, an option as a set byte followed by its value's capture and a struct as its members' captures back to back, else the property's size. */
		static int32 GetCapturedSize(const FProperty& Property)
		{
			if (const FOptionalProperty* OptionalProperty = CastField<FOptionalProperty>(&Property))
			{
				return 1 + GetCapturedSize(*OptionalProperty->GetValueProperty());
			}
			if (Property.IsA<FBoolProperty>())
			{
				return 1;
			}
			if (Property.IsA<FObjectProperty>())
			{
				return sizeof(FWeakObjectPtr);
			}
			if (const FStructProperty* StructProperty = CastField<FStructProperty>(&Property))
			{
				int32 CapturedSize = 0;
				ForEachCapturedStructMember(*StructProperty, [&CapturedSize](const FProperty& Member) { CapturedSize += GetCapturedSize(Member); });
				return CapturedSize;
			}
			return Property.GetSize();
		}

		/** Captured holds the bytes of an FWeakObjectPtr, as the var source wrote them, not a pointer to the object. Copied out, since a captured reference that follows an option's set byte is not aligned for an FWeakObjectPtr. */
		static FWeakObjectPtr ReadCapturedObject(const void* Captured)
		{
			FWeakObjectPtr Reference;
			FMemory::Memcpy(&Reference, Captured, sizeof(FWeakObjectPtr));
			return Reference;
		}

		/** Whether a captured option of a ValueProperty reads as set: the rule of FCadencePredictsVarStateSource, which restores a set option whose captured object is gone as unset. */
		static bool IsCapturedOptionSet(const FProperty& ValueProperty, const uint8* Captured)
		{
			return *Captured != 0 && (!ValueProperty.IsA<FObjectProperty>() || ReadCapturedObject(Captured + 1).Get() != nullptr);
		}

		/**
		 * The kind, type and value of one var that is neither an option nor a struct, from Value: the live value in its object (bCaptured false),
		 * or its capture (bCaptured true), aligned for the var's type. False for a property of a kind a var source does not cache.
		 */
		static bool ReadPlainVarValue(const FProperty& Property, const void* Value, bool bCaptured, FCadenceVDPredictsVar& OutVar)
		{
			if (const FInt64Property* Int64Property = CastField<FInt64Property>(&Property))
			{
				OutVar.Kind = ECadenceVDPredictsVarKind::Int;
				OutVar.IntValue = Int64Property->GetPropertyValue(Value);
				OutVar.Type = TEXT("int");
				OutVar.Value = LexToString(OutVar.IntValue);
			}
			else if (const FDoubleProperty* DoubleProperty = CastField<FDoubleProperty>(&Property))
			{
				OutVar.Kind = ECadenceVDPredictsVarKind::Float;
				OutVar.FloatValue = DoubleProperty->GetPropertyValue(Value);
				OutVar.Type = TEXT("float");
				OutVar.Value = FString::SanitizeFloat(OutVar.FloatValue);
			}
			else if (const FBoolProperty* BoolProperty = CastField<FBoolProperty>(&Property))
			{
				OutVar.Kind = ECadenceVDPredictsVarKind::Logic;
				OutVar.IntValue = (bCaptured ? *static_cast<const uint8*>(Value) != 0 : BoolProperty->GetPropertyValue(Value)) ? 1 : 0;
				OutVar.Type = TEXT("logic");
				OutVar.Value = OutVar.IntValue != 0 ? TEXT("true") : TEXT("false");
			}
			else if (const FEnumProperty* EnumProperty = CastField<FEnumProperty>(&Property))
			{
				OutVar.Kind = ECadenceVDPredictsVarKind::Enum;
				OutVar.IntValue = EnumProperty->GetUnderlyingProperty()->GetSignedIntPropertyValue(Value);
				const UEnum* Enum = EnumProperty->GetEnum();
				OutVar.Type = Enum != nullptr ? DemangleVerseName(Enum->GetFName()) : FString(TEXT("enum"));
				const FString EnumeratorName = Enum != nullptr ? Enum->GetNameStringByValue(OutVar.IntValue) : FString();
				OutVar.Value = EnumeratorName.IsEmpty() ? LexToString(OutVar.IntValue) : DemangleVerseName(FName(*EnumeratorName));
			}
			else if (const FObjectProperty* ObjectProperty = CastField<FObjectProperty>(&Property))
			{
				const UObject* Object = bCaptured ? ReadCapturedObject(Value).Get() : ObjectProperty->GetObjectPropertyValue(Value);

				OutVar.Kind = ECadenceVDPredictsVarKind::Object;
				OutVar.Type = ObjectProperty->PropertyClass != nullptr ? DemangleVerseName(ObjectProperty->PropertyClass->GetFName()) : FString(TEXT("object"));
				OutVar.Value = Object != nullptr ? DemangleVerseName(Object->GetFName()) : FString(TEXT("None"));
			}
			else
			{
				return false;
			}
			return true;
		}

		bool AppendVarValues(const FString& Name, const FProperty& Property, const void* Value, bool bCaptured, TArray<FCadenceVDPredictsVar>& OutVars)
		{
			const int32 NumVarsBefore = OutVars.Num();

			/** Through the options around the value, however many: ValueAddress follows the value while every option so far is set, and is null from the first unset one on, as it is when it comes in null. */
			const FProperty* ValueProperty = &Property;
			const void* ValueAddress = Value;
			int32 NumOptions = 0;
			int32 NumSetOptions = 0;
			while (const FOptionalProperty* OptionalProperty = CastField<FOptionalProperty>(ValueProperty))
			{
				ValueProperty = OptionalProperty->GetValueProperty();
				++NumOptions;
				if (ValueAddress == nullptr)
				{
					continue;
				}

				if (bCaptured)
				{
					const uint8* CapturedOption = static_cast<const uint8*>(ValueAddress);
					ValueAddress = IsCapturedOptionSet(*ValueProperty, CapturedOption) ? CapturedOption + 1 : nullptr;
				}
				else
				{
					ValueAddress = OptionalProperty->IsSet(ValueAddress) ? OptionalProperty->GetValuePointerForRead(ValueAddress) : nullptr;
				}
				NumSetOptions += ValueAddress != nullptr ? 1 : 0;
			}

			bool bRead = true;
			if (const FStructProperty* StructProperty = CastField<FStructProperty>(ValueProperty))
			{
				int32 CapturedOffset = 0;
				ForEachCapturedStructMember(*StructProperty, [&Name, ValueAddress, bCaptured, &OutVars, &bRead, &CapturedOffset](const FProperty& Member)
				{
					const void* MemberValue = nullptr;
					if (ValueAddress != nullptr)
					{
						MemberValue = bCaptured ? static_cast<const void*>(static_cast<const uint8*>(ValueAddress) + CapturedOffset) : Member.ContainerPtrToValuePtr<void>(ValueAddress);
					}
					CapturedOffset += GetCapturedSize(Member);
					bRead = bRead && AppendVarValues(Name + TEXT(".") + DemangleVerseName(Member.GetFName()), Member, MemberValue, bCaptured, OutVars);
				});
			}
			else
			{
				/** The value as a capture, aligned for the typed reads: a capture packs its values back to back. An unset option leaves it zeroed, and its value's kind and type are still read from it. */
				alignas(8) uint8 CapturedValue[MaxCapturedValueSize] = {};
				const bool bReadLiveValue = !bCaptured && ValueAddress != nullptr;
				if (bCaptured && ValueAddress != nullptr)
				{
					const int32 CapturedValueSize = GetCapturedSize(*ValueProperty);
					bRead = CapturedValueSize <= static_cast<int32>(sizeof(CapturedValue));
					if (bRead)
					{
						FMemory::Memcpy(CapturedValue, ValueAddress, CapturedValueSize);
					}
				}

				FCadenceVDPredictsVar& Var = OutVars.AddDefaulted_GetRef();
				Var.Name = Name;
				bRead = bRead && ReadPlainVarValue(*ValueProperty, bReadLiveValue ? ValueAddress : CapturedValue, !bReadLiveValue, Var);
			}
			if (!bRead)
			{
				OutVars.SetNum(NumVarsBefore);
				return false;
			}

			/** The options read as options around every entry the value added: a ? before the type for each option, false for the value when one of them is unset, and option{...} around that for each set one. */
			if (NumOptions > 0)
			{
				for (int32 VarIndex = NumVarsBefore; VarIndex < OutVars.Num(); ++VarIndex)
				{
					FCadenceVDPredictsVar& Added = OutVars[VarIndex];
					Added.Type = FString::ChrN(NumOptions, TEXT('?')) + Added.Type;
					if (ValueAddress == nullptr)
					{
						Added.Value = TEXT("false");
					}
					for (int32 OptionIndex = 0; OptionIndex < NumSetOptions; ++OptionIndex)
					{
						Added.Value = FString::Printf(TEXT("option{%s}"), *Added.Value);
					}
				}
			}
			return true;
		}

		/** The values Vars have in Object now. */
		static void ReadLivePredictsVars(const UObject& Object, TConstArrayView<const FProperty*> Vars, TArray<FCadenceVDPredictsVar>& OutVars)
		{
			OutVars.Reset();
			for (const FProperty* Var : Vars)
			{
				AppendVarValues(DemangleVerseName(Var->GetFName()), *Var, Var->ContainerPtrToValuePtr<void>(&Object), /*bCaptured*/ false, OutVars);
			}
		}

		/** A category of StructType entries, in order; none for no entries, so a payload carries only the categories its particle has records in. */
		template<typename StructType>
		static void AddCategory(Chaos::VisualDebugger::FChaosVDParticleExtraData& Payload, FName CategoryName, FName ChannelId, TConstArrayView<StructType> Entries)
		{
			if (Entries.IsEmpty())
			{
				return;
			}
			Chaos::VisualDebugger::FChaosVDExtraDataCategory& Category = Payload.Categories.AddDefaulted_GetRef();
			Category.CategoryName = CategoryName;
			Category.SourceChannelId = ChannelId;
			Category.Entries.Reserve(Entries.Num());
			for (const StructType& Entry : Entries)
			{
				Category.AddEntry(StructType::StaticStruct(), &Entry);
			}
		}

		/** Game thread only; the emptied per-particle containers of the closed game-thread frames, so the next frame's entries fill containers that already have their capacity. */
		static TArray<FAccumulated>& GetSpareGameThreadAccumulated()
		{
			static TArray<FAccumulated> Spare;
			return Spare;
		}

		/** ParticleId's entry in GameThreadFrame, made on first use from a spare container when there is one. */
		static FAccumulated& FindOrAddGameThreadAccumulated(FAccumulator& GameThreadFrame, int32 ParticleId)
		{
			if (FAccumulated* Found = GameThreadFrame.Find(ParticleId))
			{
				return *Found;
			}
			TArray<FAccumulated>& Spare = GetSpareGameThreadAccumulated();
			return GameThreadFrame.Add(ParticleId, Spare.IsEmpty() ? FAccumulated() : Spare.Pop(EAllowShrinking::No));
		}

		void AccumulateInputFrame(FRecordTargets& Targets, const FRecordParticleIds& Ids, FCadenceVDInputFrame&& InputFrame, FCadenceVDStats& Stats)
		{
			if (Ids.PhysicsParticleId == INDEX_NONE && Ids.GameThreadParticleId == INDEX_NONE)
			{
				Stats.InputRaisesUnmapped += InputFrame.Raises.Num();
				return;
			}
			if (Ids.GameThreadParticleId != INDEX_NONE)
			{
				TArray<FCadenceVDInputFrame>& GameThreadFrames = FindOrAddGameThreadAccumulated(Targets.GameThreadFrame, Ids.GameThreadParticleId).InputFrames;
				if (Ids.PhysicsParticleId == INDEX_NONE)
				{
					GameThreadFrames.Add(MoveTemp(InputFrame));
					return;
				}
				GameThreadFrames.Add(InputFrame);
			}
			Targets.Pending.FindOrAdd(Ids.PhysicsParticleId).InputFrames.Add(MoveTemp(InputFrame));
			++Stats.InputFramesEmitted;
		}

		void AccumulatePredictsVarsFrame(FRecordTargets& Targets, const FRecordParticleIds& Ids, FCadenceVDPredictsVarsFrame&& VarsFrame, FCadenceVDStats& Stats)
		{
			if (VarsFrame.Vars.IsEmpty())
			{
				return;
			}
			if (Ids.PhysicsParticleId == INDEX_NONE && Ids.GameThreadParticleId == INDEX_NONE)
			{
				++Stats.PredictsVarObjectsUnmapped;
				return;
			}
			if (Ids.GameThreadParticleId != INDEX_NONE)
			{
				TArray<FCadenceVDPredictsVarsFrame>& GameThreadFrames = FindOrAddGameThreadAccumulated(Targets.GameThreadFrame, Ids.GameThreadParticleId).VarsFrames;
				if (Ids.PhysicsParticleId == INDEX_NONE)
				{
					GameThreadFrames.Add(MoveTemp(VarsFrame));
					return;
				}
				GameThreadFrames.Add(VarsFrame);
			}
			Targets.Pending.FindOrAdd(Ids.PhysicsParticleId).VarsFrames.Add(MoveTemp(VarsFrame));
			++Stats.PredictsVarFramesEmitted;
		}

		Chaos::VisualDebugger::FChaosVDParticleExtraData BuildPayload(const FAccumulated& Accumulated)
		{
			Chaos::VisualDebugger::FChaosVDParticleExtraData Payload;
			AddCategory<FCadenceVDInputFrame>(Payload, GetInputsCategoryName(), GetInputsChannelId(), Accumulated.InputFrames);
			AddCategory<FCadenceVDPredictsVarsFrame>(Payload, GetPredictsVarsCategoryName(), GetPredictsVarsChannelId(), Accumulated.VarsFrames);
			return Payload;
		}

		/** Cuts Entries to its newest MaxEntries; the number cut. */
		template<typename StructType>
		static int32 ClampToNewest(TArray<StructType>& Entries, int32 MaxEntries)
		{
			const int32 NumDropped = FMath::Max(0, Entries.Num() - MaxEntries);
			if (NumDropped > 0)
			{
				Entries.RemoveAt(0, NumDropped);
			}
			return NumDropped;
		}

		bool FlushRecords(FPendingRecords& Pending, int32 PhysicsStep, FCadenceVDStats& Stats, TFunctionRef<void(int32 ParticleId, const FAccumulated& Accumulated)> TracePayload)
		{
			if (Pending.Accumulator.IsEmpty())
			{
				return false;
			}

			/**
			 * A second payload in the physics frame of the last one would replace it in the viewer, so entries wait for the next step; while they
			 * wait (physics paused or stalled) a category that outgrows the viewer's limit keeps its newest entries, so only the particle that
			 * outgrew it loses anything, and only its oldest.
			 */
			if (PhysicsStep == Pending.LastFlushPhysicsStep)
			{
				for (TPair<int32, FAccumulated>& Particle : Pending.Accumulator)
				{
					Stats.RecordEntriesDropped += ClampToNewest(Particle.Value.InputFrames, MaxEntriesPerCategory) + ClampToNewest(Particle.Value.VarsFrames, MaxEntriesPerCategory);
				}
				++Stats.FlushesSkipped;
				return false;
			}

			for (TPair<int32, FAccumulated>& Particle : Pending.Accumulator)
			{
				/** The viewer drops a whole payload that has a category over its limit, so the oldest entries go instead. */
				Stats.RecordEntriesDropped += ClampToNewest(Particle.Value.InputFrames, MaxEntriesPerCategory) + ClampToNewest(Particle.Value.VarsFrames, MaxEntriesPerCategory);
				TracePayload(Particle.Key, Particle.Value);
				++Stats.PayloadsTraced;
			}
			Pending.Accumulator.Reset();
			Pending.LastFlushPhysicsStep = PhysicsStep;
			return true;
		}

		void TraceGameThreadFrameRecords(FAccumulator& GameThreadFrame, FCadenceVDStats& Stats, TFunctionRef<void(int32 ParticleId, const FAccumulated& Accumulated)> TracePayload)
		{
			for (TPair<int32, FAccumulated>& Particle : GameThreadFrame)
			{
				/**
				 * One frame's entries: one input frame per driven entity and one vars frame per object of it, so a category passes the viewer's
				 * limit only for an entity with more than MaxEntriesPerCategory objects holding vars, which the cut covers.
				 */
				Stats.RecordEntriesDropped += ClampToNewest(Particle.Value.InputFrames, MaxEntriesPerCategory) + ClampToNewest(Particle.Value.VarsFrames, MaxEntriesPerCategory);
				TracePayload(Particle.Key, Particle.Value);
				Stats.InputFramesTracedOnGameThread += Particle.Value.InputFrames.Num();
				Stats.PredictsVarFramesTracedOnGameThread += Particle.Value.VarsFrames.Num();

				Particle.Value.InputFrames.Reset();
				Particle.Value.VarsFrames.Reset();
				GetSpareGameThreadAccumulated().Add(MoveTemp(Particle.Value));
			}
			GameThreadFrame.Reset();
		}

		static FCadenceVDInputRaise MakeRaise(const UInputAction* Action, const FVector& Value, ETriggerEvent TriggerEvent, float ElapsedTime, ECadenceVDInputRole Role, uint64 RecordedFrame, bool bResimulating)
		{
			FCadenceVDInputRaise Record;
			Record.ActionName = DemangleVerseName(Action ? Action->GetFName() : NAME_None);
			Record.Value = Value;
			Record.TriggerEvent = TriggerEvent;
			Record.ElapsedTime = ElapsedTime;
			Record.Role = Role;
			Record.RecordedFrame = RecordedFrame;
			Record.bResimulating = bResimulating;
			return Record;
		}

		FCadenceVDInputRaise MakeRemoteInputRaise(const UInputAction* Action, ETriggerEvent TriggerEvent, const FCadenceInputEntry& Entry, uint64 RecordedFrame, bool bResim)
		{
			/** The value and elapsed time CadenceSceneGraph signals the player's Verse input with; ConvertToType converts in place, so it runs on a copy. */
			FInputActionValue Converted = Entry.Value;
			const FVector Value = Converted.ConvertToType(EInputActionValueType::Axis3D).Get<FVector>();
			FCadenceVDInputRaise Record = MakeRaise(Action, Value, TriggerEvent, Entry.ElapsedProcessedTime, ECadenceVDInputRole::ClientSimProxy, RecordedFrame, bResim);

			/** Whole, where the forwarded entry says the server raised it. */
			Record.StepFraction = FMath::Clamp(Entry.SubStepFraction, 0.0f, 1.0f);
			return Record;
		}

		FCadenceVDInputRaise MakeServerInputRaise(const UInputAction* Action, const FVector& Value, ETriggerEvent TriggerEvent, float ElapsedTime, uint64 RecordedFrame, const FCadenceOwnerInputRaise* OwnerRaise)
		{
			FCadenceVDInputRaise Record = MakeRaise(Action, Value, TriggerEvent, ElapsedTime, ECadenceVDInputRole::Server, RecordedFrame, /*bResimulating*/ false);
			if (OwnerRaise != nullptr)
			{
				Record.StepFraction = FMath::Clamp(OwnerRaise->StepFraction, 0.0f, 1.0f);
				Record.Kind = static_cast<ECadenceVDInputRaiseKind>(OwnerRaise->Kind);
			}
			return Record;
		}

		void CountRecordedRaise(const FCadenceVDInputRaise& Raise, FCadenceVDStats& Stats)
		{
			++Stats.InputRaisesBuffered;
			const int32 RoleIndex = static_cast<int32>(Raise.Role);
			if (ensure(RoleIndex >= 0 && RoleIndex < static_cast<int32>(UE_ARRAY_COUNT(Stats.InputRaisesByRole))))
			{
				++Stats.InputRaisesByRole[RoleIndex];
			}
		}

		void AddResimRaises(uint8 ResimKind, uint64 CadenceFrameNumber, TFunctionRef<void(uint64 Frame, FRecordedVerseInputVisitor Visit)> ForEachRecorded, TArray<FCadenceVDInputRaise>& OutRaises)
		{
			/** Only a replay frame re-raises local input; a partial step steps the restored state without any. */
			if (ResimKind != FCadenceVDFrameInfo::ResimKindResimFrame)
			{
				return;
			}
			ForEachRecorded(CadenceFrameNumber, [&OutRaises, CadenceFrameNumber](const UInputAction* Action, const FVector& Value, ETriggerEvent TriggerEvent, float ElapsedTime)
			{
				OutRaises.Add(MakeRaise(Action, Value, TriggerEvent, ElapsedTime, ECadenceVDInputRole::ClientResim, CadenceFrameNumber, /*bResimulating*/ true));
			});
		}

		/** Buffers Raise for Player in World's open game-thread frame, or counts it outside a frame and drops it. */
		static void BufferRaise(const UWorld& World, const APlayerState* Player, const FCadenceVDInputRaise& Raise)
		{
			/** Without an open frame nothing is buffered; only a world that already has a track counts the raise, so a world Cadence does not trace allocates none. */
			if (GetOpenFrameInfo(World) == nullptr)
			{
				if (FCadenceVDStats* Stats = FindStats(World))
				{
					++Stats->InputRaisesOutsideFrame;
				}
				return;
			}

			FBufferedRaise& Buffered = FindOrAddWorldRecords(World).FrameRaises.AddDefaulted_GetRef();
			Buffered.Player = Player;
			Buffered.Raise = Raise;
			CountRecordedRaise(Raise, FindOrAddStats(World));
		}

		static void HandleServerInputRaised(UVerseReplicatedInputDataComponent& Component, const UInputAction* Action, const FVector& Value, ETriggerEvent TriggerEvent, float ElapsedTime)
		{
			const UWorld* World = Component.GetWorld();
			if (World == nullptr || !IsInputRecordsEnabled())
			{
				return;
			}
			LLM_SCOPE_BYTAG(Cadence_VisualDebugger);
			const uint64 RecordedFrame = UCadenceSubsystem::GetLocalInputFrameKey(World);

			/** Cadence raising the owner's input raises it through this component; any other delivery has no raise in progress. */
			const UCadenceInputSubsystem* Input = World->GetSubsystem<UCadenceInputSubsystem>();
			const FCadenceOwnerInputRaise* OwnerRaise = Input ? Input->GetOwnerInputRaiseInProgress() : nullptr;
			if (OwnerRaise != nullptr && OwnerRaise->Raiser != &Component)
			{
				OwnerRaise = nullptr;
			}
			BufferRaise(*World, ResolveRaisingPlayer(Component), MakeServerInputRaise(Action, Value, TriggerEvent, ElapsedTime, RecordedFrame, OwnerRaise));
		}

		static void HandleClientInputExecuted(UVerseReplicatedInputDataComponent& Component, const UInputAction* Action, const FVector& Value, ETriggerEvent TriggerEvent, float ElapsedTime)
		{
			const UWorld* World = Component.GetWorld();
			if (World == nullptr || !IsInputRecordsEnabled())
			{
				return;
			}
			LLM_SCOPE_BYTAG(Cadence_VisualDebugger);
			const uint64 RecordedFrame = UCadenceSubsystem::GetLocalInputFrameKey(World);
			FCadenceVDInputRaise Raise = MakeRaise(Action, Value, TriggerEvent, ElapsedTime, ECadenceVDInputRole::ClientLocal, RecordedFrame, /*bResimulating*/ false);

			/** Whole, where in its step the frame the player raised it in began. */
			if (const FCadenceVDFrameInfo* OpenFrame = GetOpenFrameInfo(*World))
			{
				Raise.StepFraction = FMath::Clamp(OpenFrame->SubStepFraction, 0.0f, 1.0f);
			}
			BufferRaise(*World, ResolveRaisingPlayer(Component), Raise);
		}

		static void HandleClientRemoteInputFired(const APlayerState& SourcePS, const UInputAction* Action, ETriggerEvent TriggerEvent, const FCadenceInputEntry& Entry, uint64 /*LocalFrame*/, bool bResim)
		{
			const UWorld* World = SourcePS.GetWorld();
			if (World == nullptr || !IsInputRecordsEnabled())
			{
				return;
			}
			LLM_SCOPE_BYTAG(Cadence_VisualDebugger);
			const uint64 RecordedFrame = UCadenceSubsystem::GetLocalInputFrameKey(World);
			BufferRaise(*World, &SourcePS, MakeRemoteInputRaise(Action, TriggerEvent, Entry, RecordedFrame, bResim));
		}

		static void BindRaiseSources(const UWorld& World, FWorldRecords& Records)
		{
			if (Records.bRaiseSourcesBound)
			{
				return;
			}
			Records.bRaiseSourcesBound = true;
			if (GRaiseSourcesBoundWorlds++ == 0)
			{
				GServerInputRaisedHandle = UVerseReplicatedInputDataComponent::OnServerInputRaised().AddStatic(&HandleServerInputRaised);
				GClientInputExecutedHandle = UVerseReplicatedInputDataComponent::OnClientInputExecuted().AddStatic(&HandleClientInputExecuted);
			}

			/** Only a client fires it, and only a client's resim asks whether it is bound. */
			if (World.GetNetMode() == NM_Client)
			{
				if (UCadenceInputSubsystem* Input = World.GetSubsystem<UCadenceInputSubsystem>())
				{
					Records.BoundInputSubsystem = Input;
					Records.RemoteInputFiredHandle = Input->OnClientRemoteInputFired.AddStatic(&HandleClientRemoteInputFired);
				}
			}
		}

		static void UnbindRaiseSources(FWorldRecords& Records)
		{
			if (!Records.bRaiseSourcesBound)
			{
				return;
			}
			Records.bRaiseSourcesBound = false;
			if (UCadenceInputSubsystem* Input = Records.BoundInputSubsystem.Get())
			{
				Input->OnClientRemoteInputFired.Remove(Records.RemoteInputFiredHandle);
			}
			Records.BoundInputSubsystem.Reset();
			Records.RemoteInputFiredHandle.Reset();

			if (ensure(GRaiseSourcesBoundWorlds > 0) && --GRaiseSourcesBoundWorlds == 0)
			{
				UVerseReplicatedInputDataComponent::OnServerInputRaised().Remove(GServerInputRaisedHandle);
				UVerseReplicatedInputDataComponent::OnClientInputExecuted().Remove(GClientInputExecutedHandle);
				GServerInputRaisedHandle.Reset();
				GClientInputExecutedHandle.Reset();
			}
		}

		/** In a replay frame, buffers what the replay re-raised for each local player without UCadencePlayerInput, which no delegate reports. */
		static void BufferResimRaises(const UWorld& World, const FCadenceVDFrameInfo& FrameInfo, FWorldRecords& Records, FCadenceVDStats& Stats)
		{
			const FRecordedVerseInputReader& Reader = GetRecordedVerseInputReader();
			if (FrameInfo.ResimKind != FCadenceVDFrameInfo::ResimKindResimFrame || !Reader)
			{
				return;
			}

			/** Game thread only, reused so a recording frame allocates nothing per player. */
			static TArray<FCadenceVDInputRaise> ResimRaises;
			for (FConstPlayerControllerIterator It = World.GetPlayerControllerIterator(); It; ++It)
			{
				const APlayerController* PC = It->Get();
				const APlayerState* Player = PC ? PC->PlayerState.Get() : nullptr;
				if (Player == nullptr || !PC->IsLocalController() || UCadenceInputSubsystem::HasLocalRecorder(PC))
				{
					continue;
				}

				ResimRaises.Reset();
				AddResimRaises(FrameInfo.ResimKind, FrameInfo.CadenceFrameNumber, [&Reader, PC](uint64 Frame, FRecordedVerseInputVisitor Visit) { Reader(*PC, Frame, Visit); }, ResimRaises);
				for (const FCadenceVDInputRaise& Raise : ResimRaises)
				{
					FBufferedRaise& Buffered = Records.FrameRaises.AddDefaulted_GetRef();
					Buffered.Player = Player;
					Buffered.Raise = Raise;

					/** Whole, where in its step the replayed frame began. */
					Buffered.Raise.StepFraction = FMath::Clamp(FrameInfo.SubStepFraction, 0.0f, 1.0f);
					CountRecordedRaise(Buffered.Raise, Stats);
				}
			}
		}

		const APlayerState* FileInputFrameOfSource(FRecordTargets& Targets, const ICadenceStateSource& Source, const UObject& Object, const FCadenceVDInputFrame& FrameFields,
			TFunctionRef<void(const APlayerState& Player, TArray<FCadenceVDInputRaise>& OutRaises)> GetRaises, TFunctionRef<FRecordParticleIds()> GetParticleIds, FCadenceVDStats& Stats)
		{
			/** Asked before the driving player, so a source that only describes part of an entity neither files nor counts as unmapped. */
			if (!Source.RecordsInputsForVD())
			{
				return nullptr;
			}
			const APlayerState* Player = Source.GetDrivingPlayer_GameThread();
			if (Player == nullptr)
			{
				return nullptr;
			}

			FCadenceVDInputFrame EntityFrame = FrameFields;
			EntityFrame.PlayerId = Player->GetPlayerId();
			GetRaises(*Player, EntityFrame.Raises);
			const FRecordParticleIds Ids = GetParticleIds();
			EntityFrame.EntityName = DemangleVerseName(Ids.EntityName.IsNone() ? MakeSourceEntityName(Source, Object) : Ids.EntityName);
			AccumulateInputFrame(Targets, Ids, MoveTemp(EntityFrame), Stats);
			return Player;
		}

		FCadenceVDInputFrame MakeInputFrameFields(const FCadenceVDFrameInfo& FrameInfo)
		{
			FCadenceVDInputFrame FrameFields;
			FrameFields.EncodedStamp = FrameInfo.EncodedStamp;
			FrameFields.Step = FrameInfo.Step;
			FrameFields.SubStepFraction = FrameInfo.SubStepFraction;
			FrameFields.CadenceFrameNumber = FrameInfo.CadenceFrameNumber;
			FrameFields.ResimKind = static_cast<ECadenceVDResimKind>(FrameInfo.ResimKind);
			return FrameFields;
		}

		FCadenceVDPredictsVarsFrame MakePredictsVarsFrameFields(const FCadenceVDFrameInfo& FrameInfo)
		{
			FCadenceVDPredictsVarsFrame FrameFields;
			FrameFields.EncodedStamp = FrameInfo.EncodedStamp;
			FrameFields.Step = FrameInfo.Step;
			FrameFields.SubStepFraction = FrameInfo.SubStepFraction;
			FrameFields.CadenceFrameNumber = FrameInfo.CadenceFrameNumber;
			FrameFields.ResimKind = static_cast<ECadenceVDResimKind>(FrameInfo.ResimKind);
			return FrameFields;
		}

		/** Files the input frame of every entity a player drives in the frame that just closed. */
		static void FileInputFrames(const UWorld& World, const FCadenceVDFrameInfo& FrameInfo, FWorldRecords& Records, FCadenceVDStats& Stats)
		{
			const FCadenceVDInputFrame FrameFields = MakeInputFrameFields(FrameInfo);

			/** Every driven entity files the frame, with no raises when its player raised none, so a particle's payload names each frame of the engine frame. */
			static TArray<const APlayerState*> FiledPlayers;
			FiledPlayers.Reset();
			if (const UCadenceStateCacheSubsystem* Cache = UCadenceStateCacheSubsystem::GetActiveFor(&World))
			{
				FRecordTargets Targets{ Records.Pending.Accumulator, Records.GameThreadFrame };
				Cache->ForEachTrackedSourceForVD([&World, &FrameFields, &Records, &Targets, &Stats](const ICadenceStateSource& Source, const UObject& Object)
				{
					const auto GetRaises = [&Records](const APlayerState& Player, TArray<FCadenceVDInputRaise>& OutRaises)
					{
						for (const FBufferedRaise& Buffered : Records.FrameRaises)
						{
							if (Buffered.Player.Get() == &Player)
							{
								OutRaises.Add(Buffered.Raise);
							}
						}
					};
					const auto GetParticleIds = [&World, &Source, &Object]()
					{
						FRecordParticleIds Ids = FindRecordParticleIds(World, Source, Object);
						Ids.EntityName = GetGameThreadEntityName(World, Source, Object);
						return Ids;
					};
					if (const APlayerState* Player = FileInputFrameOfSource(Targets, Source, Object, FrameFields, GetRaises, GetParticleIds, Stats))
					{
						FiledPlayers.AddUnique(Player);
					}
				});
			}

			for (const FBufferedRaise& Buffered : Records.FrameRaises)
			{
				const APlayerState* Player = Buffered.Player.Get();
				if (Player == nullptr || !FiledPlayers.Contains(Player))
				{
					++Stats.InputRaisesUnmapped;
				}
			}
		}

		void FilePredictsVarsOfSource(FRecordTargets& Targets, const ICadenceStateSource& Source, const UObject& Object, const FPredictsVarsResolver& Resolver, TFunctionRef<FRecordParticleIds()> GetParticleIds,
			const FCadenceVDPredictsVarsFrame& FrameFields, const UCadenceStateCacheSubsystem* ClientCache, FCadenceVDStats& Stats)
		{
			/** Game thread only, reused so a recording frame allocates nothing per object. */
			static TArray<const FProperty*> Vars;
			static TArray<uint8> Blob;

			/** Found for the first object of the source that has vars, so a source whose objects have none costs no body walk. */
			TOptional<FRecordParticleIds> ParticleIds;
			const uint64 LeavingSlot = FrameFields.CadenceFrameNumber + 1;
			const auto FileObject = [&Targets, &Resolver, &GetParticleIds, &FrameFields, &ParticleIds, &Stats, ClientCache, LeavingSlot](const UObject& VarsObject)
			{
				ResolvePredictsVars(Resolver, VarsObject, Vars);
				if (Vars.IsEmpty())
				{
					return;
				}

				FCadenceVDPredictsVarsFrame VarsFrame = FrameFields;
				VarsFrame.ObjectName = DemangleVerseName(VarsObject.GetFName());
				if (ClientCache != nullptr && ClientCache->ReadRecordedOpaqueState(&VarsObject, LeavingSlot, Blob) && !Blob.IsEmpty())
				{
					VarsFrame.bFromStateCache = true;

					/**
					 * The stamp of the server state the slot holds: the source's own when one was noted for it, else the slot's, as
					 * RunPartialPredictedStep aligns it. A slot holding prediction only has none.
					 */
					FCadenceAuthoritativeSlot Slot;
					if (ClientCache->ReadAuthoritativeSlot(&VarsObject, LeavingSlot, Slot) && (Slot.bSummaryAuthoritative || Slot.bOpaqueAuthoritative))
					{
						if (Slot.AuthoritativeStamp != INDEX_NONE)
						{
							VarsFrame.SourceStamp = Slot.AuthoritativeStamp;
						}
						else if (const FCadenceFrameMeta* Meta = ClientCache->FindFrameMeta(LeavingSlot))
						{
							VarsFrame.SourceStamp = Meta->AuthoritativeStamp;
						}
					}
					if (!DecodePredictsVarsFromList(Vars, Blob, VarsFrame.Vars))
					{
						++Stats.PredictsVarDecodeFailures;
						return;
					}
				}
				else
				{
					ReadLivePredictsVars(VarsObject, Vars, VarsFrame.Vars);
				}

				if (!ParticleIds.IsSet())
				{
					ParticleIds = GetParticleIds();
				}
				AccumulatePredictsVarsFrame(Targets, ParticleIds.GetValue(), MoveTemp(VarsFrame), Stats);
			};

			FileObject(Object);

			/** A client has a source of its own for each object with vars, which files them; the server has none, so the entity source names them. */
			if (ClientCache == nullptr)
			{
				Source.ForEachRelatedObjectForVD([&FileObject, &Object](const UObject& RelatedObject)
				{
					if (&RelatedObject != &Object)
					{
						FileObject(RelatedObject);
					}
				});
			}
		}

		/**
		 * Files, for every tracked object with cacheable <predicts> vars, their values as the frame that just closed left them. A client reads the
		 * state cache's slot the frame leaves, which is what its prediction holds there (or the server state, once consumed into it); an object
		 * the cache holds no opaque state for, and every object on a server, is read live, so the entry says which it was. The vars of a
		 * PartialStep frame are the slot the step starts from, as nothing recaptures after it.
		 */
		static void FilePredictsVarsFrames(const UWorld& World, const FCadenceVDFrameInfo& FrameInfo, FWorldRecords& Records, FCadenceVDStats& Stats)
		{
			const UCadenceStateCacheSubsystem* Cache = UCadenceStateCacheSubsystem::GetActiveFor(&World);
			if (Cache == nullptr)
			{
				return;
			}

			const FCadenceVDPredictsVarsFrame FrameFields = MakePredictsVarsFrameFields(FrameInfo);
			const UCadenceStateCacheSubsystem* ClientCache = World.GetNetMode() == NM_Client ? Cache : nullptr;
			FRecordTargets Targets{ Records.Pending.Accumulator, Records.GameThreadFrame };
			Cache->ForEachTrackedSourceForVD([&World, &FrameFields, &Targets, &Stats, ClientCache](const ICadenceStateSource& Source, const UObject& Object)
			{
				const auto GetParticleIds = [&World, &Source, &Object]() { return FindRecordParticleIds(World, Source, Object); };
				FilePredictsVarsOfSource(Targets, Source, Object, GetPredictsVarsResolver(), GetParticleIds, FrameFields, ClientCache, Stats);
			});
		}

		void BeginGameThreadFrameRecords(const UWorld& World)
		{
			if (IsInputRecordsEnabled())
			{
				BindRaiseSources(World, FindOrAddWorldRecords(World));
			}
		}

#if WITH_DEV_AUTOMATION_TESTS
		static FOnCadenceVDPayloadTraced& GetPayloadTracedDelegate()
		{
			static FOnCadenceVDPayloadTraced PayloadTraced;
			return PayloadTraced;
		}

		static FOnCadenceVDPayloadTraced& GetGameThreadPayloadTracedDelegate()
		{
			static FOnCadenceVDPayloadTraced PayloadTraced;
			return PayloadTraced;
		}
#endif

		/** Traces the game-thread-keyed records of World's closing game-thread frame into that frame, one payload per game-thread particle. */
		static void TraceGameThreadFrameRecordsOfWorld(const UWorld& World, FWorldRecords& Records, FCadenceVDStats& Stats)
		{
			if (Records.GameThreadFrame.IsEmpty())
			{
				return;
			}

			/** The payload belongs to the game-thread track, so it follows that track's channel; the frame is still open, so the viewer files it there. */
			if (!IsGameThreadTrackEnabled())
			{
				Records.GameThreadFrame.Reset();
				return;
			}
			const int32 GameThreadSolverId = GetOrCreateGameThreadSolverId(World);
			TraceGameThreadFrameRecords(Records.GameThreadFrame, Stats, [&World, GameThreadSolverId](int32 ParticleId, const FAccumulated& Accumulated)
			{
				Chaos::VisualDebugger::FChaosVDParticleExtraData Payload = BuildPayload(Accumulated);
				Chaos::VisualDebugger::TraceChaosVDParticleExtraData(GameThreadSolverId, ParticleId, Payload);
#if WITH_DEV_AUTOMATION_TESTS
				GetGameThreadPayloadTracedDelegate().Broadcast(World, ParticleId, Accumulated, Payload);
#endif
			});
		}
	}

	bool IsInputRecordsEnabled()
	{
		return FChaosVisualDebuggerTrace::IsTracing() && CVDDC_CadenceInputs.IsValid() && CVDDC_CadenceInputs->IsChannelEnabled();
	}

	bool IsPredictsVarsRecordsEnabled()
	{
		return FChaosVisualDebuggerTrace::IsTracing() && CVDDC_CadencePredictsVars.IsValid() && CVDDC_CadencePredictsVars->IsChannelEnabled();
	}

	void SetPredictsVarsResolver(FPredictsVarsResolver&& Resolver)
	{
		check(IsInGameThread());
		Private::GetPredictsVarsResolver() = MoveTemp(Resolver);
	}

	bool DecodePredictsVars(const UObject& Object, TConstArrayView<uint8> Blob, TArray<FCadenceVDPredictsVar>& OutVars)
	{
		TArray<const FProperty*> Vars;
		Private::ResolvePredictsVars(Private::GetPredictsVarsResolver(), Object, Vars);
		return DecodePredictsVarsFromList(Vars, Blob, OutVars);
	}

	bool DecodePredictsVarsFromList(TConstArrayView<const FProperty*> Properties, TConstArrayView<uint8> Blob, TArray<FCadenceVDPredictsVar>& OutVars)
	{
		OutVars.Reset();
		int32 StateSize = 0;
		for (const FProperty* Property : Properties)
		{
			if (Property == nullptr)
			{
				return false;
			}
			StateSize += Private::GetCapturedSize(*Property);
		}
		if (StateSize != Blob.Num())
		{
			return false;
		}

		OutVars.Reserve(Properties.Num());
		int32 Offset = 0;
		for (const FProperty* Property : Properties)
		{
			if (!Private::AppendVarValues(Private::DemangleVerseName(Property->GetFName()), *Property, Blob.GetData() + Offset, /*bCaptured*/ true, OutVars))
			{
				OutVars.Reset();
				return false;
			}
			Offset += Private::GetCapturedSize(*Property);
		}
		return true;
	}

	void SetRecordedVerseInputReader(FRecordedVerseInputReader&& Reader)
	{
		check(IsInGameThread());
		Private::GetRecordedVerseInputReader() = MoveTemp(Reader);
	}

	void UnbindRecords(const UWorld* World)
	{
		check(IsInGameThread());
		if (World == nullptr)
		{
			return;
		}

		/** A world that stays engaged while this one stops keeps its own records and sources; this one's must not outlive its engagement. */
		if (Private::FWorldRecords* Records = Private::FindWorldRecords(*World))
		{
			Private::UnbindRaiseSources(*Records);
			Private::GetWorldRecords().Remove(TObjectKey<UWorld>(World));
		}
	}

	void EndGameThreadFrameRecords(const UWorld& World, const FCadenceVDFrameInfo& FrameInfo)
	{
		const bool bInputs = IsInputRecordsEnabled();
		const bool bPredictsVars = IsPredictsVarsRecordsEnabled();
		if (!bInputs && !bPredictsVars)
		{
			if (Private::FWorldRecords* Records = Private::FindWorldRecords(World))
			{
				Records->FrameRaises.Reset();
				Private::UnbindRaiseSources(*Records);
			}
			return;
		}

		LLM_SCOPE_BYTAG(Cadence_VisualDebugger);
		Private::FWorldRecords& Records = Private::FindOrAddWorldRecords(World);
		ON_SCOPE_EXIT{ Records.FrameRaises.Reset(); };
		FCadenceVDStats& Stats = Private::FindOrAddStats(World);
		if (bInputs)
		{
			Private::BufferResimRaises(World, FrameInfo, Records, Stats);
			Private::FileInputFrames(World, FrameInfo, Records, Stats);
		}
		else
		{
			Private::UnbindRaiseSources(Records);
		}
		if (bPredictsVars)
		{
			Private::FilePredictsVarsFrames(World, FrameInfo, Records, Stats);
		}
		Private::TraceGameThreadFrameRecordsOfWorld(World, Records, Stats);
	}

	void EndEngineFrameRecords(const UWorld& World)
	{
		Private::FWorldRecords* Records = Private::FindWorldRecords(World);
		if (Records == nullptr)
		{
			return;
		}

		/** Tracing stopped or a channel went off: no frame closes to notice it, so the raise sources are released here. */
		if (Records->bRaiseSourcesBound && (!IsInputRecordsEnabled() || !IsGameThreadTrackEnabled()))
		{
			Private::UnbindRaiseSources(*Records);
		}
		if (Records->Pending.Accumulator.IsEmpty())
		{
			return;
		}

		/** The payload is filed under the physics solver frame open in the recording when it arrives, so it is keyed by the physics solver's id. */
		const FPhysScene* PhysicsScene = World.GetPhysicsScene();
		Chaos::FPhysicsSolver* Solver = PhysicsScene ? PhysicsScene->GetSolver() : nullptr;
		const int32 PhysicsSolverId = CVD_TRACE_GET_SOLVER_ID_FROM_WORLD(&World);
		if ((!IsInputRecordsEnabled() && !IsPredictsVarsRecordsEnabled()) || Solver == nullptr || PhysicsSolverId == INDEX_NONE)
		{
			Records->Pending.Accumulator.Reset();
			return;
		}

		/** The internal step moves once per dispatched physics step under both frame models, on server and client alike (see ReadPhysicsClock). */
		LLM_SCOPE_BYTAG(Cadence_VisualDebugger);
		const int32 PhysicsStep = Solver->GetMarshallingManager().GetInternalStep_External();
		Private::FlushRecords(Records->Pending, PhysicsStep, Private::FindOrAddStats(World), [&World, PhysicsSolverId](int32 ParticleId, const Private::FAccumulated& Accumulated)
		{
			Chaos::VisualDebugger::FChaosVDParticleExtraData Payload = Private::BuildPayload(Accumulated);
			Chaos::VisualDebugger::TraceChaosVDParticleExtraData(PhysicsSolverId, ParticleId, Payload);
#if WITH_DEV_AUTOMATION_TESTS
			Private::GetPayloadTracedDelegate().Broadcast(World, ParticleId, Accumulated, Payload);
#endif
		});
	}

#if WITH_DEV_AUTOMATION_TESTS
	FOnCadenceVDPayloadTraced& OnPayloadTraced()
	{
		return Private::GetPayloadTracedDelegate();
	}

	FOnCadenceVDPayloadTraced& OnGameThreadPayloadTraced()
	{
		return Private::GetGameThreadPayloadTracedDelegate();
	}
#endif
}

#undef LOCTEXT_NAMESPACE

#endif // WITH_CHAOS_VISUAL_DEBUGGER
