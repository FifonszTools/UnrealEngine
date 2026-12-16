// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PredictsVarTypesProbe.h"

#include "Cadence/CadenceReports.h"
#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "Cadence/CadenceVisualDebugger.h"
#include "CadenceTestWorlds.h"
#include "Entity.h"
#include "EntityTestUtils.h"
#include "EntityVerseEngineSubsystem.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "IVersePredictsModule.h"
#include "Misc/AutomationTest.h"
#include "Misc/CString.h"
#include "Misc/Optional.h"
#include "ReplicationEntityComponent.h"
#include "SimulationEntity.h"
#include "Tests/EnsureScope.h"
#include "Tests/NetTestHelpers.h"
#include "TransformEntityComponent.h"
#include "UObject/EnumProperty.h"
#include "UObject/GarbageCollection.h"
#include "UObject/PropertyOptional.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "Utils/ContentScopeRepository.h"
#include "VerseExecution.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseVM/VVMVerseStruct.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace CadenceSceneGraphTests
{

/** What the probe's six option vars hold, each unset or its value: OptionalMode by its enumerator's number, OptionalTarget by the object, and OptionalNested, an option of an option of an int, by the option inside it. */
struct FPredictsVarTypesOptions
{
	TOptional<int64> Count;
	TOptional<bool> Armed;
	TOptional<double> Ratio;
	TOptional<int64> Mode;
	TOptional<UObject*> Target;
	TOptional<TOptional<int64>> Nested;

	/** What OptionalNested holds with its outer option set: Inner, the option inside it, set or not. */
	static TOptional<TOptional<int64>> MakeNested(TOptional<int64> Inner)
	{
		TOptional<TOptional<int64>> Result;
		Result.Emplace(Inner);
		return Result;
	}

	bool operator==(const FPredictsVarTypesOptions& Other) const
	{
		return Count == Other.Count && Armed == Other.Armed && Ratio == Other.Ratio && Mode == Other.Mode && Target == Other.Target && Nested == Other.Nested;
	}

	/** For a failed check's message. Target reads as its address: the specs compare the object and never dereference it. */
	FString ToString() const
	{
		return FString::Printf(TEXT("Count=%s Armed=%s Ratio=%s Mode=%s Target=%s Nested=%s"),
			Count.IsSet() ? *LexToString(Count.GetValue()) : TEXT("unset"),
			Armed.IsSet() ? *LexToString(Armed.GetValue()) : TEXT("unset"),
			Ratio.IsSet() ? *FString::SanitizeFloat(Ratio.GetValue()) : TEXT("unset"),
			Mode.IsSet() ? *LexToString(Mode.GetValue()) : TEXT("unset"),
			Target.IsSet() ? *FString::Printf(TEXT("%p"), Target.GetValue()) : TEXT("unset"),
			!Nested.IsSet() ? TEXT("unset") : Nested.GetValue().IsSet() ? *FString::Printf(TEXT("option{%lld}"), Nested.GetValue().GetValue()) : TEXT("option{unset}"));
	}
};

/**
 * What a value of the probe's struct holds in its <predicts> members: Mode by its enumerator's number, Target by the object, null when the
 * option is unset, Level and Depth, the members of the struct inside it and of the struct inside that, OptionalLevel, the Level of the
 * optional struct inside it, unset when that is, and Nested, an option of an option of an int, by the option inside it.
 */
struct FPredictsVarTypesRecord
{
	int64 Count = 0;
	double Ratio = 0.0;
	bool bArmed = false;
	int64 Mode = 0;
	UObject* Target = nullptr;
	int64 Level = 0;
	int64 Depth = 0;
	TOptional<int64> OptionalLevel;
	TOptional<TOptional<int64>> Nested;

	bool operator==(const FPredictsVarTypesRecord& Other) const
	{
		return Count == Other.Count && Ratio == Other.Ratio && bArmed == Other.bArmed && Mode == Other.Mode && Target == Other.Target && Level == Other.Level && Depth == Other.Depth
			&& OptionalLevel == Other.OptionalLevel && Nested == Other.Nested;
	}

	/** For a failed check's message: what Record holds, or unset. */
	static FString ToString(const TOptional<FPredictsVarTypesRecord>& Record)
	{
		if (!Record.IsSet())
		{
			return TEXT("unset");
		}
		const FPredictsVarTypesRecord& Value = Record.GetValue();
		return FString::Printf(TEXT("{Count=%lld Ratio=%s Armed=%s Mode=%lld Target=%p Inner.Level=%lld Inner.Core.Depth=%lld OptionalInner.Level=%s Nested=%s}"), Value.Count, *FString::SanitizeFloat(Value.Ratio), *LexToString(Value.bArmed),
			Value.Mode, Value.Target, Value.Level, Value.Depth,
			Value.OptionalLevel.IsSet() ? *LexToString(Value.OptionalLevel.GetValue()) : TEXT("unset"),
			!Value.Nested.IsSet() ? TEXT("unset") : Value.Nested.GetValue().IsSet() ? *FString::Printf(TEXT("option{%lld}"), Value.Nested.GetValue().GetValue()) : TEXT("option{unset}"));
	}
};

/** What the three struct vars of a probe's Records object hold: Record, unset when the var is not the probe's struct, OptionalRecord, unset when the option is, and DoubleRecord, an option of an option, by the option inside it. */
struct FPredictsVarTypesRecords
{
	TOptional<FPredictsVarTypesRecord> Record;
	TOptional<FPredictsVarTypesRecord> Optional;
	TOptional<TOptional<FPredictsVarTypesRecord>> Double;

	/** All three vars holding Value, DoubleRecord inside both its options. */
	static FPredictsVarTypesRecords AllHolding(const TOptional<FPredictsVarTypesRecord>& Value)
	{
		FPredictsVarTypesRecords Records{ .Record = Value, .Optional = Value };
		Records.Double.Emplace(Value);
		return Records;
	}

	bool operator==(const FPredictsVarTypesRecords& Other) const
	{
		return Record == Other.Record && Optional == Other.Optional && Double == Other.Double;
	}

	/** For a failed check's message. */
	FString ToString() const
	{
		return FString::Printf(TEXT("Record=%s OptionalRecord=%s DoubleRecord=%s"), *FPredictsVarTypesRecord::ToString(Record), *FPredictsVarTypesRecord::ToString(Optional),
			Double.IsSet() ? *FString::Printf(TEXT("option{%s}"), *FPredictsVarTypesRecord::ToString(Double.GetValue())) : TEXT("unset"));
	}
};

/**
 * A <predicts> var that references an object, that is an option, or that is a struct, is cached for resimulation.
 * A reference in sync is captured and keeps its object while the client replays, a reference the server changed reaches the client and is what a
 * later correction restores, a reference the client alone changed goes back to the server's object, and a reference to an object that is garbage
 * or collected is restored as null and stays null.
 * An option, of an int, a logic, a float, an enum, an object or another option, in sync, unset or set, is captured and keeps its state while the
 * client replays, an option the server sets, unsets or changes from one value to another reaches the client and is what a later correction
 * restores, an option the client alone set goes back to unset, and a set option whose object is garbage or collected is restored unset and
 * stays unset.
 * A struct, with a member of every kind a capture holds, an option of an option, and a struct, an optional struct and a struct two deep
 * inside it, by itself, inside an option and inside an option of an option: in sync it compares equal to the server's and keeps its members
 * while the client replays, and a rewind leaves its member that is not <predicts> alone; each part the server changes alone reaches the
 * client and is what a later correction restores; a struct the client alone replaced, and options of one the client alone set or unset, go
 * back to the server's; a set option inside it whose object is garbage or collected is restored unset and stays unset. A struct with a
 * member a capture cannot hold, itself or in a struct inside it, is not cached, and follows the server through the stock write.
 * A rotation, which Predicts replicates as one native value and not by <predicts> members, and a transform, which holds one, are cached:
 * the server's reach the client, a change to the rotation inside the transform alone included, they stay while the client replays, and
 * what the client alone put in them goes back to the server's.
 */
BEGIN_DEFINE_CADENCE_SPEC(FPredictsVarTypesTest, UE::Cadence::Tests::FWorldsSpecBase, "Cadence.SceneGraph.PredictsVarTypes", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	FSetupEntityNetTests SetupNetTests;

	verse::entity* ServerEntity = nullptr;
	verse::predicts_var_types_probe* ServerProbe = nullptr;
	verse::predicts_var_types_probe* ClientProbe = nullptr;

	/** What the probe's Target, Other and Decoy vars reference once the client holds the server's values. Compared, never dereferenced: a test marks ClientTarget as garbage. */
	UObject* ServerTarget = nullptr;
	UObject* ClientTarget = nullptr;
	UObject* ClientOther = nullptr;
	UObject* ClientDecoy = nullptr;

	/** What the client probe's OptionalTarget held once the client had the server's set options. Compared, never dereferenced: a test marks it as garbage. */
	UObject* ClientOptionalTarget = nullptr;

	/** What Target inside the client's struct vars held once the client had the structs the server set. Compared, never dereferenced: a test marks it as garbage. */
	UObject* ClientRecordTarget = nullptr;

	/** The numbers of the enumerators Idle, Active and Done of OptionalMode's enum. */
	TOptional<int64> ModeIdle;
	TOptional<int64> ModeActive;
	TOptional<int64> ModeDone;

	/** Game-thread resims of the client's world that replayed at least one frame, since the worlds were set up. */
	int32 ClientResims = 0;
	FDelegateHandle ResimHandle;

	/** Received states of the client's Records object that were compared with the client's prediction, and those of them that did not match it, since the worlds were set up. */
	int32 RecordsCompares = 0;
	int32 RecordsMismatches = 0;
	FDelegateHandle CorrectionHandle;

	static constexpr int32 MaxSetupTicks = 300;
	/** Frames each side holds its packets back under Cadence, so a received state lands on a frame the client has already left. */
	static constexpr uint32 LagFrames = 4;
	/** How long a change the server made may take to reach the client's head: the lag both ways and the payload interval on top. */
	static constexpr int32 MaxCorrectionTicks = 150;
	/** How long the client's handler may take to act on a flag the server set. */
	static constexpr int32 MaxClientChangeTicks = 120;
	static constexpr int32 NumNudges = 12;
	static constexpr int32 TicksPerNudge = 10;

	virtual bool SetUpWorlds() override
	{
		Fixture.LagFrames = LagFrames;
		ServerEntity = nullptr;
		ServerProbe = nullptr;
		ClientProbe = nullptr;
		ServerTarget = nullptr;
		ClientTarget = nullptr;
		ClientOther = nullptr;
		ClientDecoy = nullptr;
		ClientOptionalTarget = nullptr;
		ClientRecordTarget = nullptr;
		ModeIdle.Reset();
		ModeActive.Reset();
		ModeDone.Reset();
		ClientResims = 0;
		RecordsCompares = 0;
		RecordsMismatches = 0;

		SetupNetTests.SetReplicationSystem(EReplicationSystem::Iris);
		SetupNetTests.BeforeEach();
		if (!TestNotNull(TEXT("Verse.Predicts.Enabled cvar exists"), IConsoleManager::Get().FindConsoleVariable(TEXT("Verse.Predicts.Enabled"))))
		{
			return false;
		}
		Fixture.CVars.SetInt(TEXT("Verse.Predicts.Enabled"), 1);
		Fixture.CVars.SetInt(TEXT("cadence.Debug.Reports"), 1);

		UE::Cadence::Tests::FFixtureOptions Options = FixtureOptions();
		Options.OnWorldsCreated = [this](UE::Net::FTestWorlds& TestWorld) { SetupNetTests.OnTestWorldCreated(TestWorld); };
		if (!Fixture.SetUp(*this, Options))
		{
			return false;
		}

		{
			/** Predicts reads GWorld to tell server from client, and the probe is a server object. */
			UE::Cadence::Tests::FScopedGWorld ServerGWorld(Fixture.ServerContext.World);
			verse::simulation_entity* ServerSim = ASimulationEntity::GetSimulationEntity(Fixture.ServerContext.World, Fixture.ServerContext.World->PersistentLevel);
			if (!TestNotNull(TEXT("Fixture setup: server simulation entity"), ServerSim))
			{
				return false;
			}
			ServerEntity = FEntityAutomationAccess::CreateEntity(ServerSim);
			if (!TestNotNull(TEXT("Fixture setup: the probe entity"), ServerEntity))
			{
				return false;
			}
			/** Replicated, so the client owns the probe object a replicated <predicts> handler's Self resolves to. */
			UE::SceneGraphAPI::GetOrCreateTransientComponentByType<verse::replication_component>(ServerEntity);
			ServerEntity->CreateComponentNative<verse::transform_component>();
			ServerProbe = ServerEntity->CreateComponentNative<verse::predicts_var_types_probe>();
			if (!TestNotNull(TEXT("Fixture setup: the probe"), ServerProbe))
			{
				return false;
			}
		}
		/** The heartbeat keeps payloads arriving for the probe. */
		CallOn(Fixture.ServerContext.World, [this]() { ServerProbe->SetHeartbeatOn(verse::FExecutionContext::GetActiveContext(), true); });

		if (!TestTrue(FString::Printf(TEXT("Fixture setup: Cadence engaged on the server and the client within %d ticks"), MaxSetupTicks), Fixture.TickUntilEngaged(MaxSetupTicks)))
		{
			return false;
		}

		ResimHandle = UE::Cadence::Reports::OnResim().AddLambda([this](const FCadenceResimReport& Report)
		{
			if (Fixture.ClientContext.World != nullptr && Report.World == Fixture.ClientContext.World && Report.ResimulatedFrames > 0)
			{
				++ClientResims;
			}
		});
		CorrectionHandle = UE::Cadence::Reports::OnCorrection().AddLambda([this](const FCadenceCorrectionReport& Report)
		{
			/** A state dropped before the compare, or copied in by the misprediction timeout, judged nothing the server sent. */
			if (Report.bOpaque && Report.Dropped == ECadenceDroppedArrival::None && !Report.bTimeoutCorrected && ClientProbe != nullptr && Report.Object == FindRecords(ClientProbe))
			{
				++RecordsCompares;
				RecordsMismatches += Report.bOpaqueMatched ? 0 : 1;
			}
		});

		/** The entity must replicate, Predicts must deliver the handler and the client must have run it. */
		const bool bClientReady = Fixture.TickUntil([this]()
		{
			FindClientProbe();
			return ClientProbe != nullptr && ReadHeartbeat(Fixture.ClientContext.World, ClientProbe) > 0;
		}, MaxSetupTicks);
		if (!TestTrue(FString::Printf(TEXT("Fixture setup: the client has the probe and runs its <predicts> handler within %d ticks"), MaxSetupTicks), bClientReady))
		{
			return false;
		}

		/** Past the first corrections after engaging, and past the first payloads the client's var source consumed. */
		Fixture.Tick(60);

		ServerTarget = ReadReference(ServerProbe, "Target");
		ClientTarget = ReadReference(ClientProbe, "Target");
		ClientOther = ReadReference(ClientProbe, "Other");
		ClientDecoy = ReadReference(ClientProbe, "Decoy");
		const bool bThreeObjects = ClientTarget != nullptr && ClientOther != nullptr && ClientDecoy != nullptr && ClientTarget != ClientOther && ClientTarget != ClientDecoy && ClientOther != ClientDecoy;
		if (!TestTrue(TEXT("Fixture setup: Target, Other and Decoy are object-reference <predicts> vars, and reference three objects on the client"), ServerTarget != nullptr && bThreeObjects))
		{
			return false;
		}

		if (!TestTrue(TEXT("Fixture setup: the probe's six option <predicts> vars are options of an int, a logic, a float, an enum, an object and an option of an int, on the server and the client"), HasOptionVars(ServerProbe) && HasOptionVars(ClientProbe)))
		{
			return false;
		}

		ModeIdle = FindModeEnumerator(ClientProbe, TEXT("Idle"));
		ModeActive = FindModeEnumerator(ClientProbe, TEXT("Active"));
		ModeDone = FindModeEnumerator(ClientProbe, TEXT("Done"));
		if (!TestTrue(TEXT("Fixture setup: OptionalMode's enum has the enumerators Idle, Active and Done"), ModeIdle.IsSet() && ModeActive.IsSet() && ModeDone.IsSet()))
		{
			return false;
		}
		if (!TestTrue(TEXT("Fixture setup: every option starts unset on the server and the client"), OptionsUnset(ServerProbe) && OptionsUnset(ClientProbe)))
		{
			return false;
		}
		if (!TestTrue(TEXT("Fixture setup: the probe's Records object holds Record, a struct <predicts> var with every member at its default, OptionalRecord, an unset option of that struct, and DoubleRecord, an unset option of an option of it, on the server and the client"), RecordsAtDefault(ServerProbe) && RecordsAtDefault(ClientProbe)))
		{
			return false;
		}
		auto&& CountsAtDefault = [](const verse::predicts_var_types_probe* Probe) { return ReadStructVarCount(Probe, "Label") == TOptional<int64>(0) && ReadStructVarCount(Probe, "Tagged") == TOptional<int64>(0); };
		if (!TestTrue(TEXT("Fixture setup: the Records object's Label and Tagged are struct <predicts> vars with their Count at its default, on the server and the client"), CountsAtDefault(ServerProbe) && CountsAtDefault(ClientProbe)))
		{
			return false;
		}

		const UCadenceStateCacheSubsystem* ClientStateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
		return TestTrue(TEXT("Fixture setup: the client tracks the <predicts> vars of the probe and of its Records object"), ClientStateCache != nullptr && ClientStateCache->IsTracked(ClientProbe) && ClientStateCache->IsTracked(FindRecords(ClientProbe)));
	}

	void FindClientProbe()
	{
		if (ClientProbe != nullptr || ServerEntity == nullptr || !Fixture.TestWorld.IsValid())
		{
			return;
		}
		verse::entity* ClientEntity = Cast<verse::entity>(Fixture.TestWorld->FindReplicatedObjectOnClient(ServerEntity, Fixture.ClientId));
		ClientProbe = ClientEntity != nullptr ? ClientEntity->GetComponentByType<verse::predicts_var_types_probe>() : nullptr;
	}

	/** Runs Call under World's GWorld and simulation entity scope, the way a spec reaches a probe's native-callable. */
	void CallOn(UWorld* World, TFunctionRef<void()> Call)
	{
		UE::Cadence::Tests::FScopedGWorld ScopedGWorld(World);
		verse::simulation_entity* Sim = ASimulationEntity::GetSimulationEntity(World, World->PersistentLevel);
		UContentScopeRepository::FScopeGuard ScopeGuard(UEntityVerseEngineSubsystem::Get()->GetContentScopeRepository(), Sim);
		Call();
	}

	void SetSwapOnClient(bool bSwap)
	{
		CallOn(Fixture.ServerContext.World, [this, bSwap]() { ServerProbe->SetSwapOnClient(verse::FExecutionContext::GetActiveContext(), bSwap); });
	}

	void SetClientSetsOptions(bool bSets)
	{
		CallOn(Fixture.ServerContext.World, [this, bSets]() { ServerProbe->SetClientSetsOptions(verse::FExecutionContext::GetActiveContext(), bSets); });
	}

	void SetClientClearsOptions(bool bClears)
	{
		CallOn(Fixture.ServerContext.World, [this, bClears]() { ServerProbe->SetClientClearsOptions(verse::FExecutionContext::GetActiveContext(), bClears); });
	}

	void SetClientChangesRecords(bool bChanges)
	{
		CallOn(Fixture.ServerContext.World, [this, bChanges]() { ServerProbe->SetClientChangesRecords(verse::FExecutionContext::GetActiveContext(), bChanges); });
	}

	void SetClientUnsetsRecords(bool bUnsets)
	{
		CallOn(Fixture.ServerContext.World, [this, bUnsets]() { ServerProbe->SetClientUnsetsRecords(verse::FExecutionContext::GetActiveContext(), bUnsets); });
	}

	int64 ReadHeartbeat(UWorld* World, verse::predicts_var_types_probe* Probe)
	{
		int64 Value = 0;
		CallOn(World, [Probe, &Value]() { Value = Probe->ReadHeartbeat(verse::FExecutionContext::GetActiveContext()).Get(0); });
		return Value;
	}

	int64 ReadServerNudges(UWorld* World, verse::predicts_var_types_probe* Probe)
	{
		int64 Value = 0;
		CallOn(World, [Probe, &Value]() { Value = Probe->ReadServerNudges(verse::FExecutionContext::GetActiveContext()).Get(0); });
		return Value;
	}

	/** The property of the <predicts> var VarName of Container, a probe or the object its Records var references, or null when Container's class has no such var. */
	static const FProperty* FindVarProperty(const UObject* Container, const ANSICHAR* VarName)
	{
		const UVerseClass* Class = Container != nullptr ? Cast<UVerseClass>(Container->GetClass()) : nullptr;
		const FPredictsVarInfo* Var = Class != nullptr ? Class->FindPredictsVar(FAnsiString(VarName)) : nullptr;
		return Var != nullptr ? Class->FindPropertyByName(Var->PropertyName) : nullptr;
	}

	/** The object Probe's <predicts> var VarName references; null when it references none, or when the var is not an object reference. */
	static UObject* ReadReference(const verse::predicts_var_types_probe* Probe, const ANSICHAR* VarName)
	{
		const UObject* Container = Probe;
		const FObjectProperty* Property = CastField<FObjectProperty>(FindVarProperty(Probe, VarName));
		return Property != nullptr ? Property->GetObjectPropertyValue_InContainer(Container) : nullptr;
	}

	/** Container's <predicts> var VarName when it is an option whose value is a ValuePropertyType, else null. */
	template<typename ValuePropertyType>
	static const FOptionalProperty* FindOptionVar(const UObject* Container, const ANSICHAR* VarName)
	{
		const FOptionalProperty* Property = CastField<FOptionalProperty>(FindVarProperty(Container, VarName));
		return Property != nullptr && Property->GetValueProperty()->IsA<ValuePropertyType>() ? Property : nullptr;
	}

	/** The value of Probe's option <predicts> var VarName, as ReadValue reads it from the value's property and address; unset when the option is, or when the var is not an option of a ValuePropertyType. */
	template<typename ValuePropertyType, typename ValueType>
	static TOptional<ValueType> ReadOption(const verse::predicts_var_types_probe* Probe, const ANSICHAR* VarName, TFunctionRef<ValueType(const ValuePropertyType& ValueProperty, const void* Value)> ReadValue)
	{
		const FOptionalProperty* Property = FindOptionVar<ValuePropertyType>(Probe, VarName);
		if (Property == nullptr)
		{
			return TOptional<ValueType>();
		}

		const UObject* Container = Probe;
		const void* Option = Property->ContainerPtrToValuePtr<void>(Container);
		if (!Property->IsSet(Option))
		{
			return TOptional<ValueType>();
		}
		return ReadValue(*CastFieldChecked<ValuePropertyType>(Property->GetValueProperty()), Property->GetValuePointerForRead(Option));
	}

	/** What Probe's six option vars hold. */
	static FPredictsVarTypesOptions ReadOptions(const verse::predicts_var_types_probe* Probe)
	{
		FPredictsVarTypesOptions Values;
		Values.Count = ReadOption<FInt64Property, int64>(Probe, "OptionalCount", [](const FInt64Property& ValueProperty, const void* Value) { return ValueProperty.GetPropertyValue(Value); });
		Values.Armed = ReadOption<FBoolProperty, bool>(Probe, "OptionalArmed", [](const FBoolProperty& ValueProperty, const void* Value) { return ValueProperty.GetPropertyValue(Value); });
		Values.Ratio = ReadOption<FDoubleProperty, double>(Probe, "OptionalRatio", [](const FDoubleProperty& ValueProperty, const void* Value) { return ValueProperty.GetPropertyValue(Value); });
		Values.Mode = ReadOption<FEnumProperty, int64>(Probe, "OptionalMode", [](const FEnumProperty& ValueProperty, const void* Value) { return ValueProperty.GetUnderlyingProperty()->GetSignedIntPropertyValue(Value); });
		Values.Target = ReadOption<FObjectProperty, UObject*>(Probe, "OptionalTarget", [](const FObjectProperty& ValueProperty, const void* Value) { return ValueProperty.GetObjectPropertyValue(Value); });
		Values.Nested = ReadOption<FOptionalProperty, TOptional<int64>>(Probe, "OptionalNested", [](const FOptionalProperty& InnerProperty, const void* Inner)
		{
			const FInt64Property* IntProperty = CastField<FInt64Property>(InnerProperty.GetValueProperty());
			return IntProperty != nullptr && InnerProperty.IsSet(Inner) ? TOptional<int64>(IntProperty->GetPropertyValue(InnerProperty.GetValuePointerForRead(Inner))) : TOptional<int64>();
		});
		return Values;
	}

	/** Whether Probe's six option vars are options of an int, a logic, a float, an enum, an object and an option of an int. */
	static bool HasOptionVars(const verse::predicts_var_types_probe* Probe)
	{
		const FOptionalProperty* Nested = FindOptionVar<FOptionalProperty>(Probe, "OptionalNested");
		if (Nested == nullptr || !CastFieldChecked<FOptionalProperty>(Nested->GetValueProperty())->GetValueProperty()->IsA<FInt64Property>())
		{
			return false;
		}
		return FindOptionVar<FInt64Property>(Probe, "OptionalCount") != nullptr && FindOptionVar<FBoolProperty>(Probe, "OptionalArmed") != nullptr && FindOptionVar<FDoubleProperty>(Probe, "OptionalRatio") != nullptr
			&& FindOptionVar<FEnumProperty>(Probe, "OptionalMode") != nullptr && FindOptionVar<FObjectProperty>(Probe, "OptionalTarget") != nullptr;
	}

	/** The number of the enumerator of OptionalMode's enum that reads VerseName in Verse source; unset when the enum has none. */
	static TOptional<int64> FindModeEnumerator(const verse::predicts_var_types_probe* Probe, const TCHAR* VerseName)
	{
		const FOptionalProperty* Property = FindOptionVar<FEnumProperty>(Probe, "OptionalMode");
		const UEnum* Enum = Property != nullptr ? CastFieldChecked<FEnumProperty>(Property->GetValueProperty())->GetEnum() : nullptr;
		if (Enum == nullptr)
		{
			return TOptional<int64>();
		}

		/** Matched by how the name ends: Verse mangles some names with a prefix (UE::Cadence::VD::Private::DemangleVerseName). */
		for (int32 EnumeratorIndex = 0; EnumeratorIndex < Enum->NumEnums(); ++EnumeratorIndex)
		{
			if (Enum->GetNameStringByIndex(EnumeratorIndex).EndsWith(VerseName, ESearchCase::CaseSensitive))
			{
				return Enum->GetValueByIndex(EnumeratorIndex);
			}
		}
		return TOptional<int64>();
	}

	/** Whether Probe's six option vars are all unset. */
	static bool OptionsUnset(const verse::predicts_var_types_probe* Probe)
	{
		return ReadOptions(Probe) == FPredictsVarTypesOptions();
	}

	/** The property of the <predicts> member MemberName of the Verse struct StructProperty holds values of, when the member is a PropertyType; else null. */
	template<typename PropertyType>
	static const PropertyType* FindStructMember(const FStructProperty* StructProperty, const ANSICHAR* MemberName)
	{
		const UVerseStruct* VerseStruct = StructProperty != nullptr ? Cast<UVerseStruct>(StructProperty->Struct.Get()) : nullptr;
		const FName* PropertyName = VerseStruct != nullptr ? VerseStruct->PredictsVars.Find(FAnsiString(MemberName)) : nullptr;
		return PropertyName != nullptr ? CastField<PropertyType>(VerseStruct->FindPropertyByName(*PropertyName)) : nullptr;
	}

	/** The property of the Note member of the probe's struct, which is not <predicts>, when StructProperty holds values of that struct; else null. Matched by how the name ends: Verse mangles some names with a prefix. */
	static const FInt64Property* FindRecordNote(const FStructProperty* StructProperty)
	{
		if (StructProperty == nullptr)
		{
			return nullptr;
		}

		for (TFieldIterator<FInt64Property> It(StructProperty->Struct.Get()); It; ++It)
		{
			if (It->GetName().EndsWith(TEXT("Note"), ESearchCase::CaseSensitive))
			{
				return *It;
			}
		}
		return nullptr;
	}

	/** A value of the probe's struct in a Records object: the property that holds such values, and where the value lies. Value is null for an unset option, and both are null when the var is not of a struct. */
	struct FRecordLocation
	{
		const FStructProperty* Property = nullptr;
		void* Value = nullptr;
	};

	/** The object Probe's Records var references, which holds the struct vars; null when it references none. */
	static UObject* FindRecords(const verse::predicts_var_types_probe* Probe)
	{
		return ReadReference(Probe, "Records");
	}

	/** Where the Record var of Probe's Records object lies. */
	static FRecordLocation FindRecord(const verse::predicts_var_types_probe* Probe)
	{
		UObject* Records = FindRecords(Probe);
		const FStructProperty* Property = CastField<FStructProperty>(FindVarProperty(Records, "Record"));
		return Property != nullptr ? FRecordLocation{ Property, Property->ContainerPtrToValuePtr<void>(Records) } : FRecordLocation();
	}

	/** Where the value of the OptionalRecord var of Probe's Records object lies; Value is null while the option is unset. */
	static FRecordLocation FindOptionalRecord(const verse::predicts_var_types_probe* Probe)
	{
		UObject* Records = FindRecords(Probe);
		const FOptionalProperty* Property = FindOptionVar<FStructProperty>(Records, "OptionalRecord");
		if (Property == nullptr)
		{
			return FRecordLocation();
		}

		const void* Option = Property->ContainerPtrToValuePtr<void>(Records);
		return FRecordLocation{ CastFieldChecked<FStructProperty>(Property->GetValueProperty()), Property->IsSet(Option) ? const_cast<void*>(Property->GetValuePointerForRead(Option)) : nullptr };
	}

	/** What the value at Location holds in its <predicts> members; unset when Location has no value, or when its struct is not the probe's. */
	static TOptional<FPredictsVarTypesRecord> ReadRecordValue(const FRecordLocation& Location)
	{
		const FInt64Property* Count = FindStructMember<FInt64Property>(Location.Property, "Count");
		const FDoubleProperty* Ratio = FindStructMember<FDoubleProperty>(Location.Property, "Ratio");
		const FBoolProperty* Armed = FindStructMember<FBoolProperty>(Location.Property, "Armed");
		const FEnumProperty* Mode = FindStructMember<FEnumProperty>(Location.Property, "Mode");
		const FOptionalProperty* Target = FindStructMember<FOptionalProperty>(Location.Property, "Target");
		const FObjectProperty* TargetObject = Target != nullptr ? CastField<FObjectProperty>(Target->GetValueProperty()) : nullptr;
		const FStructProperty* Inner = FindStructMember<FStructProperty>(Location.Property, "Inner");
		const FInt64Property* Level = FindStructMember<FInt64Property>(Inner, "Level");
		const FStructProperty* Core = FindStructMember<FStructProperty>(Inner, "Core");
		const FInt64Property* Depth = FindStructMember<FInt64Property>(Core, "Depth");
		const FOptionalProperty* OptionalInner = FindStructMember<FOptionalProperty>(Location.Property, "OptionalInner");
		const FInt64Property* OptionalLevel = OptionalInner != nullptr ? FindStructMember<FInt64Property>(CastField<FStructProperty>(OptionalInner->GetValueProperty()), "Level") : nullptr;
		const FOptionalProperty* Nested = FindStructMember<FOptionalProperty>(Location.Property, "Nested");
		const FOptionalProperty* NestedInner = Nested != nullptr ? CastField<FOptionalProperty>(Nested->GetValueProperty()) : nullptr;
		const FInt64Property* NestedInt = NestedInner != nullptr ? CastField<FInt64Property>(NestedInner->GetValueProperty()) : nullptr;
		if (Location.Value == nullptr || Count == nullptr || Ratio == nullptr || Armed == nullptr || Mode == nullptr || TargetObject == nullptr || Level == nullptr || Depth == nullptr || OptionalLevel == nullptr || NestedInt == nullptr)
		{
			return TOptional<FPredictsVarTypesRecord>();
		}

		const void* TargetOption = Target->ContainerPtrToValuePtr<void>(Location.Value);
		const void* InnerValue = Inner->ContainerPtrToValuePtr<void>(Location.Value);
		const void* OptionalInnerOption = OptionalInner->ContainerPtrToValuePtr<void>(Location.Value);
		const void* NestedOption = Nested->ContainerPtrToValuePtr<void>(Location.Value);

		FPredictsVarTypesRecord Record;
		Record.Count = Count->GetPropertyValue_InContainer(Location.Value);
		Record.Ratio = Ratio->GetPropertyValue_InContainer(Location.Value);
		Record.bArmed = Armed->GetPropertyValue_InContainer(Location.Value);
		Record.Mode = Mode->GetUnderlyingProperty()->GetSignedIntPropertyValue(Mode->ContainerPtrToValuePtr<void>(Location.Value));
		Record.Target = Target->IsSet(TargetOption) ? TargetObject->GetObjectPropertyValue(Target->GetValuePointerForRead(TargetOption)) : nullptr;
		Record.Level = Level->GetPropertyValue_InContainer(InnerValue);
		Record.Depth = Depth->GetPropertyValue_InContainer(Core->ContainerPtrToValuePtr<void>(InnerValue));
		if (OptionalInner->IsSet(OptionalInnerOption))
		{
			Record.OptionalLevel = OptionalLevel->GetPropertyValue_InContainer(OptionalInner->GetValuePointerForRead(OptionalInnerOption));
		}
		if (Nested->IsSet(NestedOption))
		{
			const void* NestedInnerOption = Nested->GetValuePointerForRead(NestedOption);
			Record.Nested = FPredictsVarTypesOptions::MakeNested(NestedInner->IsSet(NestedInnerOption) ? TOptional<int64>(NestedInt->GetPropertyValue(NestedInner->GetValuePointerForRead(NestedInnerOption))) : TOptional<int64>());
		}
		return Record;
	}

	/** What the Record var of Probe's Records object holds; unset when the var is not the probe's struct. */
	static TOptional<FPredictsVarTypesRecord> ReadRecord(const verse::predicts_var_types_probe* Probe)
	{
		return ReadRecordValue(FindRecord(Probe));
	}

	/** What the OptionalRecord var of Probe's Records object holds; unset when the option is, or when the var is not an option of the probe's struct. */
	static TOptional<FPredictsVarTypesRecord> ReadOptionalRecord(const verse::predicts_var_types_probe* Probe)
	{
		return ReadRecordValue(FindOptionalRecord(Probe));
	}

	/** What the DoubleRecord var of Probe's Records object, an option of an option of the probe's struct, holds: unset when the var is, or when it is not such an option, else the option inside it. */
	static TOptional<TOptional<FPredictsVarTypesRecord>> ReadDoubleRecord(const verse::predicts_var_types_probe* Probe)
	{
		TOptional<TOptional<FPredictsVarTypesRecord>> Result;

		UObject* Records = FindRecords(Probe);
		const FOptionalProperty* Outer = FindOptionVar<FOptionalProperty>(Records, "DoubleRecord");
		const FOptionalProperty* Inner = Outer != nullptr ? CastFieldChecked<FOptionalProperty>(Outer->GetValueProperty()) : nullptr;
		const FStructProperty* Struct = Inner != nullptr ? CastField<FStructProperty>(Inner->GetValueProperty()) : nullptr;
		if (Struct == nullptr)
		{
			return Result;
		}

		const void* OuterOption = Outer->ContainerPtrToValuePtr<void>(Records);
		if (Outer->IsSet(OuterOption))
		{
			const void* InnerOption = Outer->GetValuePointerForRead(OuterOption);
			Result.Emplace(ReadRecordValue(FRecordLocation{ Struct, Inner->IsSet(InnerOption) ? const_cast<void*>(Inner->GetValuePointerForRead(InnerOption)) : nullptr }));
		}
		return Result;
	}

	/** What the three struct vars of Probe's Records object hold. */
	static FPredictsVarTypesRecords ReadRecords(const verse::predicts_var_types_probe* Probe)
	{
		return FPredictsVarTypesRecords{ .Record = ReadRecord(Probe), .Optional = ReadOptionalRecord(Probe), .Double = ReadDoubleRecord(Probe) };
	}

	/** Note of the value at Location; unset when Location has no value, or when its struct is not the probe's. */
	static TOptional<int64> ReadNote(const FRecordLocation& Location)
	{
		const FInt64Property* Note = FindRecordNote(Location.Property);
		return Location.Value != nullptr && Note != nullptr ? TOptional<int64>(Note->GetPropertyValue_InContainer(Location.Value)) : TOptional<int64>();
	}

	/** Writes Note of the value at Location, which nothing in Verse does on a client. False when Location has no value, or when its struct is not the probe's. */
	static bool WriteNote(const FRecordLocation& Location, int64 Value)
	{
		const FInt64Property* Note = FindRecordNote(Location.Property);
		if (Location.Value == nullptr || Note == nullptr)
		{
			return false;
		}

		Note->SetPropertyValue_InContainer(Location.Value, Value);
		return true;
	}

	/** Count of the struct var VarName of Probe's Records object; unset when the var is not a struct with an int <predicts> member Count. */
	static TOptional<int64> ReadStructVarCount(const verse::predicts_var_types_probe* Probe, const ANSICHAR* VarName)
	{
		const UObject* Records = FindRecords(Probe);
		const FStructProperty* Property = CastField<FStructProperty>(FindVarProperty(Records, VarName));
		const FInt64Property* Count = FindStructMember<FInt64Property>(Property, "Count");
		return Count != nullptr ? TOptional<int64>(Count->GetPropertyValue_InContainer(Property->ContainerPtrToValuePtr<void>(Records))) : TOptional<int64>();
	}

	/** Whether the struct var VarName of the client probe's Records object holds what the server probe's does, by the struct's own compare. False when the var is not a struct. */
	bool ClientStructVarMatchesServer(const ANSICHAR* VarName) const
	{
		const UObject* ClientRecords = FindRecords(ClientProbe);
		const UObject* ServerRecords = FindRecords(ServerProbe);
		const FStructProperty* Property = CastField<FStructProperty>(FindVarProperty(ClientRecords, VarName));
		return Property != nullptr && ServerRecords != nullptr && Property->Identical(Property->ContainerPtrToValuePtr<void>(ClientRecords), Property->ContainerPtrToValuePtr<void>(ServerRecords), PPF_None);
	}

	/** Whether the struct vars of Probe's Records object are as a new probe has them: Record the probe's struct with every member at its default, OptionalRecord an unset option of that struct, and DoubleRecord an unset option of an option. */
	bool RecordsAtDefault(const verse::predicts_var_types_probe* Probe) const
	{
		return ReadRecords(Probe) == DefaultRecords() && FindOptionalRecord(Probe).Property != nullptr && FindOptionVar<FOptionalProperty>(FindRecords(Probe), "DoubleRecord") != nullptr;
	}

	/** What the struct vars hold before the server sets them. */
	FPredictsVarTypesRecords DefaultRecords() const
	{
		return FPredictsVarTypesRecords{ .Record = FPredictsVarTypesRecord{ .Mode = ModeIdle.Get(0) } };
	}

	/** What each struct var holds on the client once it follows the probe's SetRecordsOnServer. Target is the client's object for the server's, kept in ClientRecordTarget. */
	TOptional<FPredictsVarTypesRecord> ServerSetRecord() const
	{
		return FPredictsVarTypesRecord{ .Count = 7, .Ratio = 1.5, .bArmed = true, .Mode = ModeActive.Get(0), .Target = ClientRecordTarget, .Level = 7, .Depth = 7, .OptionalLevel = 7, .Nested = FPredictsVarTypesOptions::MakeNested(TOptional<int64>(7)) };
	}

	/** What the probe's client runs put in each struct var while ClientChanges is set: every member differs from what SetRecordsOnServer sets. */
	TOptional<FPredictsVarTypesRecord> ClientChangedRecord() const
	{
		return FPredictsVarTypesRecord{ .Count = 99, .Ratio = 99.5, .Mode = ModeDone.Get(0), .Level = 99, .Depth = 99, .OptionalLevel = 99, .Nested = FPredictsVarTypesOptions::MakeNested(TOptional<int64>(99)) };
	}

	/** What every run of the probe puts in each struct var while StepRecords is set: StepRecordA for 21, StepRecordB for 22. */
	TOptional<FPredictsVarTypesRecord> SteppedRecord(int64 Value) const
	{
		return FPredictsVarTypesRecord{ .Count = Value, .Ratio = static_cast<double>(Value) + 0.5, .bArmed = true, .Mode = ModeActive.Get(0), .Level = Value, .Depth = Value, .OptionalLevel = Value, .Nested = FPredictsVarTypesOptions::MakeNested(TOptional<int64>(Value)) };
	}

	/** What the client holds once it follows the probe's SetOptionsOnServer. The logic is set to false, which only the option being set tells from unset. Target is the client's object for the server's, kept in ClientOptionalTarget. */
	FPredictsVarTypesOptions ServerSetOptions() const
	{
		return FPredictsVarTypesOptions{ .Count = 7, .Armed = false, .Ratio = 1.5, .Mode = ModeIdle, .Target = ClientOptionalTarget, .Nested = FPredictsVarTypesOptions::MakeNested(TOptional<int64>(7)) };
	}

	/** What the client holds once it follows every Change...OnServer of the probe: each option set to another value than SetOptionsOnServer set. */
	FPredictsVarTypesOptions ServerChangedOptions() const
	{
		return FPredictsVarTypesOptions{ .Count = 8, .Armed = true, .Ratio = 2.5, .Mode = ModeActive, .Target = ClientOther, .Nested = FPredictsVarTypesOptions::MakeNested(TOptional<int64>(8)) };
	}

	/** What the probe's client runs put in the options while ClientSetsOptions is set. */
	FPredictsVarTypesOptions ClientSetOptions() const
	{
		return FPredictsVarTypesOptions{ .Count = 99, .Armed = true, .Ratio = 99.5, .Mode = ModeDone, .Target = ClientDecoy, .Nested = FPredictsVarTypesOptions::MakeNested(TOptional<int64>(99)) };
	}

#if WITH_CHAOS_VISUAL_DEBUGGER
	/** ReadCapturedVarText for the client probe. */
	FString ReadCapturedVarText(const TCHAR* VarName)
	{
		return ReadCapturedVarText(*ClientProbe, VarName);
	}

	/**
	 * The value the visual debugger's decoder reads for the var VarName of Object, the client probe or its Records object, from the newest
	 * capture the client's state cache holds of Object. Empty when the cache holds no capture, when the capture does not decode, or when it has
	 * no var of that name.
	 */
	FString ReadCapturedVarText(const UObject& Object, const TCHAR* VarName)
	{
		const UCadenceStateCacheSubsystem* ClientStateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
		if (ClientStateCache == nullptr)
		{
			return FString();
		}

		/** The newest capture is the one the last frame left, a frame past the head; a frame between two time-spaced captures has none of its own. */
		constexpr uint64 MaxFramesBack = 8;
		const uint64 NewestFrame = UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World) + 1;
		TArray<uint8> Capture;
		for (uint64 FramesBack = 0; FramesBack <= MaxFramesBack && FramesBack <= NewestFrame && Capture.IsEmpty(); ++FramesBack)
		{
			if (!ClientStateCache->ReadOpaqueState(&Object, NewestFrame - FramesBack, Capture))
			{
				Capture.Reset();
			}
		}

		TArray<FCadenceVDPredictsVar> Vars;
		if (Capture.IsEmpty() || !UE::Cadence::VD::DecodePredictsVars(Object, Capture, Vars))
		{
			return FString();
		}
		const FCadenceVDPredictsVar* Var = Vars.FindByPredicate([VarName](const FCadenceVDPredictsVar& Candidate) { return Candidate.Name == VarName; });
		return Var != nullptr ? Var->Value : FString();
	}

	/**
	 * The value the visual debugger reads for the entry EntryName of the var VarName of Object from the var's live value, the way it reads an
	 * object it has no capture of. Empty when Object has no such var, when the var does not read, or when it has no entry of that name.
	 */
	FString ReadLiveVarText(const UObject& Object, const ANSICHAR* VarName, const TCHAR* EntryName)
	{
		const FProperty* Property = FindVarProperty(&Object, VarName);
		TArray<FCadenceVDPredictsVar> Vars;
		if (Property == nullptr || !UE::Cadence::VD::Private::AppendVarValues(FString(VarName), *Property, Property->ContainerPtrToValuePtr<void>(&Object), /*bCaptured*/ false, Vars))
		{
			return FString();
		}
		const FCadenceVDPredictsVar* Var = Vars.FindByPredicate([EntryName](const FCadenceVDPredictsVar& Candidate) { return Candidate.Name == EntryName; });
		return Var != nullptr ? Var->Value : FString();
	}
#endif // WITH_CHAOS_VISUAL_DEBUGGER

	/** Ticks NumTicks frames. True when Holds was true after every one of them. */
	bool HoldsForTicks(int32 NumTicks, TFunctionRef<bool()> Holds)
	{
		bool bHeld = true;
		Fixture.TickUntil([&Holds, &bHeld]()
		{
			bHeld = bHeld && Holds();
			return false;
		}, NumTicks);
		return bHeld;
	}

	/**
	 * Has the server change a var the client cannot predict NumNudges times, TicksPerNudge frames apart, then ticks until the client holds every
	 * change and TicksPerNudge frames more. Each change reaches the client as a state it did not predict: the client rewinds to the frame the
	 * state landed on and replays, restoring the probe's references and options on the way. True when Holds was true after every one of those
	 * frames. Adds an error when the client does not come to hold every change.
	 */
	bool HoldsWhileServerNudges(TFunctionRef<bool()> Holds)
	{
		bool bHeld = true;
		for (int32 Nudge = 0; Nudge < NumNudges; ++Nudge)
		{
			CallOn(Fixture.ServerContext.World, [this]() { ServerProbe->NudgeServer(verse::FExecutionContext::GetActiveContext()); });
			bHeld = HoldsForTicks(TicksPerNudge, Holds) && bHeld;
		}

		const bool bNudgesArrived = Fixture.TickUntil([this, &Holds, &bHeld]()
		{
			bHeld = bHeld && Holds();
			return ReadServerNudges(Fixture.ClientContext.World, ClientProbe) == NumNudges;
		}, MaxCorrectionTicks);

		/** The last change has landed: these frames follow the replay it caused. */
		bHeld = HoldsForTicks(TicksPerNudge, Holds) && bHeld;
		TestTrue(FString::Printf(TEXT("the client holds all %d server nudges within %d more frames"), NumNudges, MaxCorrectionTicks), bNudgesArrived);
		return bHeld;
	}

	/** Has the client's handler point Target at Decoy's object, where the server never points it. False, the error added, when it did not within MaxClientChangeTicks frames. */
	bool SwapTargetOnClient()
	{
		SetSwapOnClient(true);
		const bool bSwapped = Fixture.TickUntil([this]() { return ReadReference(ClientProbe, "Target") == ClientDecoy; }, MaxClientChangeTicks);
		return TestTrue(FString::Printf(TEXT("the client's handler pointed Target at Decoy's object within %d frames"), MaxClientChangeTicks), bSwapped);
	}

	/** Marks Object, which no var on the client references, as garbage and forgets it and, when bCollectGarbage, has a garbage collection free it. False, the error added, when the collection did not. */
	bool MarkGarbageAndForget(UObject*& Object, bool bCollectGarbage)
	{
		const TWeakObjectPtr<UObject> Weak(Object);
		Object->MarkAsGarbage();
		Object = nullptr;
		if (!bCollectGarbage)
		{
			return true;
		}

		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		return TestTrue(TEXT("the garbage collection freed the object marked as garbage"), Weak.Get(/*bEvenIfGarbage*/ true) == nullptr);
	}

	/** Marks the client's first Target object as garbage once no var on the client references it and, when bCollectGarbage, has a garbage collection free it. Then has the server's state come back, and checks that the client's Target is null and stays null. */
	void TestGarbageTargetRestoresNull(bool bCollectGarbage)
	{
		if (!SwapTargetOnClient())
		{
			return;
		}

		/** No var on the client references the server's Target now; Predicts alone holds the object, as it holds one the server has let go of until it is collected. */
		if (!MarkGarbageAndForget(ClientTarget, bCollectGarbage))
		{
			return;
		}

		SetSwapOnClient(false);
		const bool bRestoredNull = Fixture.TickUntil([this]() { return ReadReference(ClientProbe, "Target") == nullptr; }, MaxCorrectionTicks);
		if (!TestTrue(FString::Printf(TEXT("the client's Target is null within %d frames: the server's object is gone on the client"), MaxCorrectionTicks), bRestoredNull))
		{
			return;
		}

		/** Every capture from here on is taken with Target null, and each nudge has the client rewind to one of them and replay. */
		const bool bStayedNull = HoldsWhileServerNudges([this]() { return ReadReference(ClientProbe, "Target") == nullptr && ReadReference(ClientProbe, "Other") == ClientOther && ReadReference(ClientProbe, "Decoy") == ClientDecoy; });
		TestTrue(TEXT("Target stayed null, and Other and Decoy kept their objects, on the client after every later frame"), bStayedNull);
	}

	/** Has the server set every option, and ticks until the client holds ServerSetOptions, with OptionalTarget at an object of its own (none of Target's, Other's and Decoy's), kept in ClientOptionalTarget. False, the error added, when the client did not within MaxCorrectionTicks frames. */
	bool SetOptionsOnServerAndFollow()
	{
		CallOn(Fixture.ServerContext.World, [this]() { ServerProbe->SetOptionsOnServer(verse::FExecutionContext::GetActiveContext()); });
		const bool bFollowed = Fixture.TickUntil([this]()
		{
			const FPredictsVarTypesOptions Client = ReadOptions(ClientProbe);
			ClientOptionalTarget = Client.Target.Get(nullptr);
			const bool bOwnObject = ClientOptionalTarget != nullptr && ClientOptionalTarget != ClientTarget && ClientOptionalTarget != ClientOther && ClientOptionalTarget != ClientDecoy;
			return bOwnObject && Client == ServerSetOptions();
		}, MaxCorrectionTicks);
		return TestTrue(FString::Printf(TEXT("the client's options hold what the server set, OptionalTarget an object of its own, within %d frames of the server setting them (the client holds %s)"), MaxCorrectionTicks, *ReadOptions(ClientProbe).ToString()), bFollowed);
	}

	/** Has the server change one set option to another value through Change, and ticks until the client's options are Expected. False, the error added, when they were not within MaxCorrectionTicks frames. */
	bool ChangeOptionOnServerAndFollow(const TCHAR* VarName, TFunctionRef<void(verse::predicts_var_types_probe& Probe)> Change, const FPredictsVarTypesOptions& Expected)
	{
		CallOn(Fixture.ServerContext.World, [this, &Change]() { Change(*ServerProbe); });
		const bool bFollowed = Fixture.TickUntil([this, &Expected]() { return ReadOptions(ClientProbe) == Expected; }, MaxCorrectionTicks);
		return TestTrue(FString::Printf(TEXT("the client's %s holds the value the server changed it to, and the other options theirs, within %d frames (the client holds %s, the server's are %s)"), VarName, MaxCorrectionTicks, *ReadOptions(ClientProbe).ToString(), *Expected.ToString()), bFollowed);
	}

	/** Has the client's handler set every option to ClientSetOptions, where the server never does. False, the error added, when it did not within MaxClientChangeTicks frames. */
	bool SetOptionsOnClient()
	{
		SetClientSetsOptions(true);
		const bool bSet = Fixture.TickUntil([this]() { return ReadOptions(ClientProbe) == ClientSetOptions(); }, MaxClientChangeTicks);
		return TestTrue(FString::Printf(TEXT("the client's handler set every option, OptionalTarget to Decoy's object, within %d frames (the client holds %s)"), MaxClientChangeTicks, *ReadOptions(ClientProbe).ToString()), bSet);
	}

	/** Has the client's handler unset every option, where the server does not. False, the error added, when it did not within MaxClientChangeTicks frames. */
	bool ClearOptionsOnClient()
	{
		SetClientClearsOptions(true);
		const bool bCleared = Fixture.TickUntil([this]() { return OptionsUnset(ClientProbe); }, MaxClientChangeTicks);
		return TestTrue(FString::Printf(TEXT("the client's handler unset every option within %d frames (the client holds %s)"), MaxClientChangeTicks, *ReadOptions(ClientProbe).ToString()), bCleared);
	}

	/** Has the client's handler unset every option and then stop. False, the error added, unless a correction puts Expected, the server's options as the client's var source holds them, back within MaxCorrectionTicks frames. */
	bool ClientClearIsCorrectedTo(const FPredictsVarTypesOptions& Expected)
	{
		if (!ClearOptionsOnClient())
		{
			return false;
		}

		SetClientClearsOptions(false);
		const bool bCorrected = Fixture.TickUntil([this, &Expected]() { return ReadOptions(ClientProbe) == Expected; }, MaxCorrectionTicks);
		return TestTrue(FString::Printf(TEXT("the client's options hold the server's again within %d frames of its handler leaving them alone (the client holds %s, the server's are %s)"), MaxCorrectionTicks, *ReadOptions(ClientProbe).ToString(), *Expected.ToString()), bCorrected);
	}

	/** Has the client's handler set every option and then stop. False, the error added, unless a correction unsets them again within MaxCorrectionTicks frames. */
	bool ClientSetIsCorrectedToUnset()
	{
		if (!SetOptionsOnClient())
		{
			return false;
		}

		SetClientSetsOptions(false);
		const bool bCorrected = Fixture.TickUntil([this]() { return OptionsUnset(ClientProbe); }, MaxCorrectionTicks);
		return TestTrue(FString::Printf(TEXT("the client's options are unset again within %d frames of its handler leaving them alone (the client holds %s)"), MaxCorrectionTicks, *ReadOptions(ClientProbe).ToString()), bCorrected);
	}

	/** Has the client hold the server's set OptionalTarget, marks that object as garbage once no var on the client references it and, when bCollectGarbage, has a garbage collection free it. Then has the server's state come back, and checks that the client's OptionalTarget is unset and stays unset while the other options hold the server's values. */
	void TestGarbageOptionRestoresUnset(bool bCollectGarbage)
	{
		if (!SetOptionsOnServerAndFollow() || !ClearOptionsOnClient())
		{
			return;
		}

		/** What the correction restores: the server's options, with OptionalTarget unset, since its object is gone on the client. */
		FPredictsVarTypesOptions Expected = ServerSetOptions();
		Expected.Target.Reset();

		/** No var on the client references the server's OptionalTarget object now; Predicts alone holds the object, as it holds one the server has let go of until it is collected. */
		if (!MarkGarbageAndForget(ClientOptionalTarget, bCollectGarbage))
		{
			return;
		}

		/** The other options coming back show the correction restored the server's state, where OptionalTarget is set to the object that is gone. */
		SetClientClearsOptions(false);
		const bool bOthersRestored = Fixture.TickUntil([this, &Expected]()
		{
			FPredictsVarTypesOptions Client = ReadOptions(ClientProbe);
			Client.Target.Reset();
			return Client == Expected;
		}, MaxCorrectionTicks);
		if (!TestTrue(FString::Printf(TEXT("the client's other options hold the server's values again within %d frames (the client holds %s)"), MaxCorrectionTicks, *ReadOptions(ClientProbe).ToString()), bOthersRestored))
		{
			return;
		}
		TestFalse(TEXT("and the client's OptionalTarget is unset: the server's object is gone on the client"), ReadOptions(ClientProbe).Target.IsSet());

		/** Every capture from here on is taken with OptionalTarget unset, and each nudge has the client rewind to one of them and replay. */
		TestTrue(TEXT("OptionalTarget stayed unset, and the other options kept the server's values, on the client after every later frame"), HoldsWhileServerNudges([this, &Expected]() { return ReadOptions(ClientProbe) == Expected; }));
	}

	/** Has the server set Record, OptionalRecord and DoubleRecord, and ticks until the client holds ServerSetRecord in all three, with Target inside them at an object of its own (none of Target's, Other's and Decoy's), kept in ClientRecordTarget. False, the error added, when the client did not within MaxCorrectionTicks frames. */
	bool SetRecordsOnServerAndFollow()
	{
		CallOn(Fixture.ServerContext.World, [this]() { ServerProbe->SetRecordsOnServer(verse::FExecutionContext::GetActiveContext()); });
		const bool bFollowed = Fixture.TickUntil([this]()
		{
			const FPredictsVarTypesRecords Client = ReadRecords(ClientProbe);
			ClientRecordTarget = Client.Record.IsSet() ? Client.Record.GetValue().Target : nullptr;
			const bool bOwnObject = ClientRecordTarget != nullptr && ClientRecordTarget != ClientTarget && ClientRecordTarget != ClientOther && ClientRecordTarget != ClientDecoy;
			return bOwnObject && Client == FPredictsVarTypesRecords::AllHolding(ServerSetRecord());
		}, MaxCorrectionTicks);
		return TestTrue(FString::Printf(TEXT("the client's struct vars hold what the server set, Target inside them an object of its own, within %d frames of the server setting them (the client holds %s)"), MaxCorrectionTicks, *ReadRecords(ClientProbe).ToString()), bFollowed);
	}

	/** Has the server change one part of its struct vars through Change, and ticks until the client's are Expected. False, the error added, when they were not within MaxCorrectionTicks frames. */
	bool ChangeRecordsOnServerAndFollow(const TCHAR* Part, TFunctionRef<void(verse::predicts_var_types_probe& Probe)> Change, const FPredictsVarTypesRecords& Expected)
	{
		CallOn(Fixture.ServerContext.World, [this, &Change]() { Change(*ServerProbe); });
		const bool bFollowed = Fixture.TickUntil([this, &Expected]() { return ReadRecords(ClientProbe) == Expected; }, MaxCorrectionTicks);
		return TestTrue(FString::Printf(TEXT("the client's %s holds what the server changed it to, and the rest of the struct vars theirs, within %d frames (the client holds %s, the server's are %s)"), Part, MaxCorrectionTicks, *ReadRecords(ClientProbe).ToString(), *Expected.ToString()), bFollowed);
	}

	/** Has the client's handler put ClientChangedRecord in Record, in OptionalRecord and in DoubleRecord, where the server does none of that. False, the error added, when it did not within MaxClientChangeTicks frames. */
	bool ChangeRecordsOnClient()
	{
		SetClientChangesRecords(true);
		const bool bChanged = Fixture.TickUntil([this]() { return ReadRecords(ClientProbe) == FPredictsVarTypesRecords::AllHolding(ClientChangedRecord()); }, MaxClientChangeTicks);
		return TestTrue(FString::Printf(TEXT("the client's handler put its own struct in every struct var within %d frames (the client holds %s)"), MaxClientChangeTicks, *ReadRecords(ClientProbe).ToString()), bChanged);
	}

	/** Ticks until the client's struct vars are Expected, the server's as the client's var source holds them. False, the error added, when no correction put them back within MaxCorrectionTicks frames of the client's handler leaving them alone. */
	bool ClientRecordsAreCorrectedTo(const FPredictsVarTypesRecords& Expected)
	{
		const bool bCorrected = Fixture.TickUntil([this, &Expected]() { return ReadRecords(ClientProbe) == Expected; }, MaxCorrectionTicks);
		return TestTrue(FString::Printf(TEXT("the client's struct vars hold the server's again within %d frames of its handler leaving them alone (the client holds %s, the server's are %s)"), MaxCorrectionTicks, *ReadRecords(ClientProbe).ToString(), *Expected.ToString()), bCorrected);
	}

	/** Has the client's handler change the structs and then stop. False, the error added, unless a correction puts Expected back. */
	bool ClientRecordChangeIsCorrectedTo(const FPredictsVarTypesRecords& Expected)
	{
		if (!ChangeRecordsOnClient())
		{
			return false;
		}

		SetClientChangesRecords(false);
		return ClientRecordsAreCorrectedTo(Expected);
	}

	/** Has the client's handler unset OptionalRecord and DoubleRecord, where the server does not, and then stop. False, the error added, unless a correction puts Expected back. */
	bool ClientUnsetIsCorrectedTo(const FPredictsVarTypesRecords& Expected)
	{
		SetClientUnsetsRecords(true);
		const bool bUnset = Fixture.TickUntil([this]()
		{
			const FPredictsVarTypesRecords Client = ReadRecords(ClientProbe);
			return !Client.Optional.IsSet() && !Client.Double.IsSet();
		}, MaxClientChangeTicks);
		if (!TestTrue(FString::Printf(TEXT("the client's handler unset OptionalRecord and DoubleRecord within %d frames"), MaxClientChangeTicks), bUnset))
		{
			return false;
		}

		SetClientUnsetsRecords(false);
		return ClientRecordsAreCorrectedTo(Expected);
	}

	/** Has the client hold the server's set structs, whose Target references an object of its own, marks that object as garbage once no var on the client references it and, when bCollectGarbage, has a garbage collection free it. Then has the server's state come back, and checks that Target inside the client's structs is unset and stays unset while their other members hold the server's values. */
	void TestGarbageRecordTargetRestoresUnset(bool bCollectGarbage)
	{
		if (!SetRecordsOnServerAndFollow() || !ChangeRecordsOnClient())
		{
			return;
		}

		/** What the correction restores: the server's structs, with Target inside each unset, since its object is gone on the client. */
		TOptional<FPredictsVarTypesRecord> WithoutTarget = ServerSetRecord();
		WithoutTarget.GetValue().Target = nullptr;
		const FPredictsVarTypesRecords Expected = FPredictsVarTypesRecords::AllHolding(WithoutTarget);

		/** No var on the client references the server's Target object now: every struct var holds the client's own struct. Predicts alone holds the object, as it holds one the server has let go of until it is collected. */
		if (!MarkGarbageAndForget(ClientRecordTarget, bCollectGarbage))
		{
			return;
		}

		SetClientChangesRecords(false);
		auto&& HoldsExpected = [this, &Expected]() { return ReadRecords(ClientProbe) == Expected; };
		const bool bRestored = Fixture.TickUntil(HoldsExpected, MaxCorrectionTicks);
		if (!TestTrue(FString::Printf(TEXT("the client's struct vars hold the server's members again, Target inside them unset, within %d frames: the server's object is gone on the client (the client holds %s, expected %s)"), MaxCorrectionTicks, *ReadRecords(ClientProbe).ToString(), *Expected.ToString()), bRestored))
		{
			return;
		}

		/** Every capture from here on is taken with Target unset, and each nudge has the client rewind to one of them and replay. */
		TestTrue(TEXT("Target inside the structs stayed unset, and their other members kept the server's values, on the client after every later frame"), HoldsWhileServerNudges(HoldsExpected));
	}

	void TearDownWorlds()
	{
		UE::Cadence::Reports::OnResim().Remove(ResimHandle);
		ResimHandle.Reset();
		UE::Cadence::Reports::OnCorrection().Remove(CorrectionHandle);
		CorrectionHandle.Reset();
		/** Shutting the worlds down cancels the probe's subscription outside a server GWorld scope, which Predicts ensures on (see PredictsInputDispatchTest). */
		FEnsureScope IgnoreTeardownUnregisterEnsure([](const FEnsureHandlerArgs& Args)
		{
			return FCStringAnsi::Strstr(Args.Expression, "IsServerWorld(GWorld)") != nullptr;
		});
		ServerEntity = nullptr;
		ServerProbe = nullptr;
		ClientProbe = nullptr;
		ServerTarget = nullptr;
		ClientTarget = nullptr;
		ClientOther = nullptr;
		ClientDecoy = nullptr;
		ClientOptionalTarget = nullptr;
		ClientRecordTarget = nullptr;
		Fixture.TearDown();
		/** Predicts keeps per-client state with no per-world cleanup, so drop it or the destroyed test worlds leak. */
		VersePredicts().ResetAllDataAndCallbacks();
		SetupNetTests.AfterEach();
	}

END_DEFINE_CADENCE_SPEC(FPredictsVarTypesTest)

void FPredictsVarTypesTest::Define()
{
	AfterEach([this]()
	{
		TearDownWorlds();
	});

	DefineForEachCadenceMode([this]()
	{
		It("a reference in sync is captured and keeps its object while the client replays", [this]()
		{
			ClientResims = 0;
			const bool bReferencesHeld = HoldsWhileServerNudges([this]() { return ReadReference(ClientProbe, "Target") == ClientTarget && ReadReference(ClientProbe, "Other") == ClientOther && ReadReference(ClientProbe, "Decoy") == ClientDecoy; });
			TestTrue(TEXT("Target, Other and Decoy referenced the same three objects on the client after every frame"), bReferencesHeld);
			TestTrue(TEXT("the client rewound and replayed frames while the references were watched"), ClientResims > 0);

#if WITH_CHAOS_VISUAL_DEBUGGER
			/** The capture a rewind restores from holds the references themselves, read here the way the visual debugger reads a capture. */
			const FString CapturedTarget = ReadCapturedVarText(TEXT("Target"));
			const FString CapturedOther = ReadCapturedVarText(TEXT("Other"));
			TestTrue(FString::Printf(TEXT("the client's newest capture of the probe holds Target's object (read \"%s\", the object is %s)"), *CapturedTarget, *ClientTarget->GetName()),
				!CapturedTarget.IsEmpty() && CapturedTarget != TEXT("None") && ClientTarget->GetName().EndsWith(CapturedTarget));
			TestTrue(FString::Printf(TEXT("and Other's object (read \"%s\", the object is %s)"), *CapturedOther, *ClientOther->GetName()),
				!CapturedOther.IsEmpty() && CapturedOther != TEXT("None") && ClientOther->GetName().EndsWith(CapturedOther));
			TestTrue(TEXT("and the two captured references differ"), CapturedTarget != CapturedOther);
#endif // WITH_CHAOS_VISUAL_DEBUGGER
		});

		It("a reference the server changes reaches the client and is what a correction restores", [this]()
		{
			/** The server's payload carries Target itself. */
			CallOn(Fixture.ServerContext.World, [this]() { ServerProbe->SwapOnServer(verse::FExecutionContext::GetActiveContext()); });
			const bool bFollowed = Fixture.TickUntil([this]() { return ReadReference(ClientProbe, "Target") == ClientOther; }, MaxCorrectionTicks);
			if (!TestTrue(FString::Printf(TEXT("the client's Target references Other's object within %d frames of the server's change"), MaxCorrectionTicks), bFollowed))
			{
				return;
			}

			/** A correction puts back the server state the client's var source holds. Had the source not taken the received reference into it, undoing the client's own change would bring back Target's first object. */
			if (!SwapTargetOnClient())
			{
				return;
			}
			SetSwapOnClient(false);
			const bool bCorrected = Fixture.TickUntil([this]() { return ReadReference(ClientProbe, "Target") != ClientDecoy; }, MaxCorrectionTicks);
			TestTrue(FString::Printf(TEXT("the client's own change to Target was undone within %d frames"), MaxCorrectionTicks), bCorrected);
			TestTrue(TEXT("and Target went back to Other's object, where the server had pointed it"), ReadReference(ClientProbe, "Target") == ClientOther);

			const bool bReferencesHeld = HoldsWhileServerNudges([this]() { return ReadReference(ClientProbe, "Target") == ClientOther && ReadReference(ClientProbe, "Other") == ClientOther && ReadReference(ClientProbe, "Decoy") == ClientDecoy; });
			TestTrue(TEXT("Target and Other referenced Other's object on the client after every later frame"), bReferencesHeld);
			TestTrue(TEXT("the server's Target references the server's Other, not its first object"), ReadReference(ServerProbe, "Target") == ReadReference(ServerProbe, "Other") && ReadReference(ServerProbe, "Target") != ServerTarget);
		});

		It("a reference only the client changes goes back to the server's object", [this]()
		{
			if (!SwapTargetOnClient())
			{
				return;
			}

			/** The server's payload carries the cleared flag alone; Target comes back from the server state the client's var source holds. */
			SetSwapOnClient(false);
			const bool bCorrected = Fixture.TickUntil([this]() { return ReadReference(ClientProbe, "Target") == ClientTarget; }, MaxCorrectionTicks);
			TestTrue(FString::Printf(TEXT("the client's Target references the server's object again within %d frames"), MaxCorrectionTicks), bCorrected);
			TestTrue(TEXT("the server's Target never changed"), ReadReference(ServerProbe, "Target") == ServerTarget);
		});

		It("a reference whose object is garbage is restored as null and stays null", [this]()
		{
			TestGarbageTargetRestoresNull(/*bCollectGarbage*/ false);
		});

		It("a reference whose object is collected is restored as null and stays null", [this]()
		{
			TestGarbageTargetRestoresNull(/*bCollectGarbage*/ true);
		});

		It("an unset option in sync stays unset while the client replays", [this]()
		{
			ClientResims = 0;
			TestTrue(TEXT("every option was unset on the client after every frame"), HoldsWhileServerNudges([this]() { return OptionsUnset(ClientProbe); }));
			TestTrue(TEXT("the client rewound and replayed frames while the options were watched"), ClientResims > 0);

#if WITH_CHAOS_VISUAL_DEBUGGER
			/** The capture a rewind restores from holds the options themselves, read here the way the visual debugger reads a capture. */
			for (const TCHAR* VarName : { TEXT("OptionalCount"), TEXT("OptionalArmed"), TEXT("OptionalRatio"), TEXT("OptionalMode"), TEXT("OptionalTarget"), TEXT("OptionalNested") })
			{
				TestEqual(FString::Printf(TEXT("the client's newest capture of the probe holds %s unset"), VarName), ReadCapturedVarText(VarName), FString(TEXT("false")));
			}
#endif // WITH_CHAOS_VISUAL_DEBUGGER
		});

		It("a set option in sync is captured and keeps its value while the client replays", [this]()
		{
			if (!SetOptionsOnServerAndFollow())
			{
				return;
			}

			const FPredictsVarTypesOptions Expected = ServerSetOptions();
			ClientResims = 0;
			TestTrue(TEXT("every option kept the server's value, OptionalTarget the same object, on the client after every frame"), HoldsWhileServerNudges([this, &Expected]() { return ReadOptions(ClientProbe) == Expected; }));
			TestTrue(TEXT("the client rewound and replayed frames while the options were watched"), ClientResims > 0);

#if WITH_CHAOS_VISUAL_DEBUGGER
			/** The capture a rewind restores from holds the options themselves, read here the way the visual debugger reads a capture. */
			const FString CapturedTarget = ReadCapturedVarText(TEXT("OptionalTarget"));
			TestEqual(TEXT("the client's newest capture of the probe holds OptionalCount's value"), ReadCapturedVarText(TEXT("OptionalCount")), FString(TEXT("option{7}")));
			TestEqual(TEXT("and OptionalArmed set to false, apart from unset"), ReadCapturedVarText(TEXT("OptionalArmed")), FString(TEXT("option{false}")));
			TestEqual(TEXT("and OptionalRatio's value"), ReadCapturedVarText(TEXT("OptionalRatio")), FString(TEXT("option{1.5}")));
			TestEqual(TEXT("and OptionalMode's enumerator"), ReadCapturedVarText(TEXT("OptionalMode")), FString(TEXT("option{Idle}")));
			TestEqual(TEXT("and OptionalNested's value inside both its options"), ReadCapturedVarText(TEXT("OptionalNested")), FString(TEXT("option{option{7}}")));
			const bool bCapturedSet = CapturedTarget.StartsWith(TEXT("option{")) && CapturedTarget.EndsWith(TEXT("}"));
			const FString CapturedObject = bCapturedSet ? CapturedTarget.Mid(7, CapturedTarget.Len() - 8) : FString();
			TestTrue(FString::Printf(TEXT("and OptionalTarget's object (read \"%s\", the object is %s)"), *CapturedTarget, *ClientOptionalTarget->GetName()),
				!CapturedObject.IsEmpty() && CapturedObject != TEXT("None") && ClientOptionalTarget->GetName().EndsWith(CapturedObject));
#endif // WITH_CHAOS_VISUAL_DEBUGGER
		});

		It("an option the server sets reaches the client and is what a correction restores", [this]()
		{
			/** The server's payload carries the set options themselves. */
			if (!SetOptionsOnServerAndFollow())
			{
				return;
			}

			/** A correction puts back the server state the client's var source holds. Had the source not taken the received options into it, undoing the client's own change would leave them unset. */
			const FPredictsVarTypesOptions Expected = ServerSetOptions();
			if (!ClientClearIsCorrectedTo(Expected))
			{
				return;
			}
			TestTrue(TEXT("every option kept the server's value, OptionalTarget the same object, on the client after every later frame"), HoldsWhileServerNudges([this, &Expected]() { return ReadOptions(ClientProbe) == Expected; }));
			TestTrue(TEXT("the server's OptionalCount is still set to its value"), ReadOptions(ServerProbe).Count == Expected.Count);
		});

		It("an option the server changes to another value reaches the client and is what a correction restores", [this]()
		{
			if (!SetOptionsOnServerAndFollow())
			{
				return;
			}

			/**
			 * One option per payload: the changed option is then the only var the client mispredicted, and it is set on both sides, so the client
			 * follows only when two set options of that kind compare by their values.
			 */
			const FPredictsVarTypesOptions Changed = ServerChangedOptions();
			FPredictsVarTypesOptions Expected = ServerSetOptions();
			Expected.Count = Changed.Count;
			if (!ChangeOptionOnServerAndFollow(TEXT("OptionalCount"), [](verse::predicts_var_types_probe& Probe) { Probe.ChangeOptionalCountOnServer(verse::FExecutionContext::GetActiveContext()); }, Expected))
			{
				return;
			}
			Expected.Armed = Changed.Armed;
			if (!ChangeOptionOnServerAndFollow(TEXT("OptionalArmed"), [](verse::predicts_var_types_probe& Probe) { Probe.ChangeOptionalArmedOnServer(verse::FExecutionContext::GetActiveContext()); }, Expected))
			{
				return;
			}
			Expected.Ratio = Changed.Ratio;
			if (!ChangeOptionOnServerAndFollow(TEXT("OptionalRatio"), [](verse::predicts_var_types_probe& Probe) { Probe.ChangeOptionalRatioOnServer(verse::FExecutionContext::GetActiveContext()); }, Expected))
			{
				return;
			}
			Expected.Mode = Changed.Mode;
			if (!ChangeOptionOnServerAndFollow(TEXT("OptionalMode"), [](verse::predicts_var_types_probe& Probe) { Probe.ChangeOptionalModeOnServer(verse::FExecutionContext::GetActiveContext()); }, Expected))
			{
				return;
			}
			Expected.Target = Changed.Target;
			if (!ChangeOptionOnServerAndFollow(TEXT("OptionalTarget"), [](verse::predicts_var_types_probe& Probe) { Probe.ChangeOptionalTargetOnServer(verse::FExecutionContext::GetActiveContext()); }, Expected))
			{
				return;
			}
			Expected.Nested = Changed.Nested;
			if (!ChangeOptionOnServerAndFollow(TEXT("OptionalNested"), [](verse::predicts_var_types_probe& Probe) { Probe.ChangeOptionalNestedOnServer(verse::FExecutionContext::GetActiveContext()); }, Expected))
			{
				return;
			}

			/** The option inside OptionalNested goes unset while the one around it stays set, which is not the var going unset: the correction below has to put back exactly that. */
			Expected.Nested = FPredictsVarTypesOptions::MakeNested(TOptional<int64>());
			if (!ChangeOptionOnServerAndFollow(TEXT("OptionalNested"), [](verse::predicts_var_types_probe& Probe) { Probe.UnsetOptionalNestedInnerOnServer(verse::FExecutionContext::GetActiveContext()); }, Expected))
			{
				return;
			}

			/** A correction puts back the server state the client's var source holds. Had the source not taken the changed options into it, undoing the client's own change would bring back the values the server first set. */
			if (!ClientClearIsCorrectedTo(Expected))
			{
				return;
			}
			TestTrue(TEXT("every option kept the value the server changed it to on the client after every later frame"), HoldsWhileServerNudges([this, &Expected]() { return ReadOptions(ClientProbe) == Expected; }));
		});

		It("an option the server unsets reaches the client and is what a correction restores", [this]()
		{
			if (!SetOptionsOnServerAndFollow())
			{
				return;
			}

			/** The server's payload carries the unset options themselves. */
			CallOn(Fixture.ServerContext.World, [this]() { ServerProbe->ClearOptionsOnServer(verse::FExecutionContext::GetActiveContext()); });
			const bool bFollowed = Fixture.TickUntil([this]() { return OptionsUnset(ClientProbe); }, MaxCorrectionTicks);
			if (!TestTrue(FString::Printf(TEXT("the client's options are unset within %d frames of the server unsetting them"), MaxCorrectionTicks), bFollowed))
			{
				return;
			}

			/** A correction puts back the server state the client's var source holds. Had the source not taken the received options into it, undoing the client's own change would bring back the values the server first set. */
			if (!ClientSetIsCorrectedToUnset())
			{
				return;
			}
			TestTrue(TEXT("every option stayed unset on the client after every later frame"), HoldsWhileServerNudges([this]() { return OptionsUnset(ClientProbe); }));
			TestTrue(TEXT("the server's options are unset"), OptionsUnset(ServerProbe));
		});

		It("an option only the client sets goes back to unset", [this]()
		{
			/** The server's payload carries the cleared flag alone; the unset options come back from the server state the client's var source holds. */
			ClientSetIsCorrectedToUnset();
			TestTrue(TEXT("the server's options never changed"), OptionsUnset(ServerProbe));
		});

		It("a set option whose object is garbage is restored unset and stays unset", [this]()
		{
			TestGarbageOptionRestoresUnset(/*bCollectGarbage*/ false);
		});

		It("a set option whose object is collected is restored unset and stays unset", [this]()
		{
			TestGarbageOptionRestoresUnset(/*bCollectGarbage*/ true);
		});

		It("a struct in sync keeps its members while the client replays", [this]()
		{
			if (!SetRecordsOnServerAndFollow())
			{
				return;
			}

			const FPredictsVarTypesRecords Expected = FPredictsVarTypesRecords::AllHolding(ServerSetRecord());
			auto&& HoldsExpected = [this, &Expected]() { return ReadRecords(ClientProbe) == Expected; };

			/** Nothing replicates Note, and nothing in Verse writes it on a client: a rewind has no value for it and has to leave it as it is. */
			constexpr int64 ClientNote = 5;
			if (!TestTrue(TEXT("the spec wrote Note in the client's Record and in its OptionalRecord"), WriteNote(FindRecord(ClientProbe), ClientNote) && WriteNote(FindOptionalRecord(ClientProbe), ClientNote)))
			{
				return;
			}

			/** The nudges change the probe alone, so nothing arrives for the Records object: its structs are restored from its captures and from nothing else. */
			ClientResims = 0;
			TestTrue(TEXT("the struct vars kept the server's members on the client after every frame"), HoldsWhileServerNudges(HoldsExpected));
			TestTrue(TEXT("the client rewound and replayed frames while the structs were watched"), ClientResims > 0);
			TestTrue(TEXT("Note kept what the spec wrote in Record and in OptionalRecord: a rewind left the member that is not <predicts> alone"),
				ReadNote(FindRecord(ClientProbe)) == TOptional<int64>(ClientNote) && ReadNote(FindOptionalRecord(ClientProbe)) == TOptional<int64>(ClientNote));

#if WITH_CHAOS_VISUAL_DEBUGGER
			/** The capture a rewind restores from holds the structs' <predicts> members, read here the way the visual debugger reads a capture, and the way it reads the live values of an object it has no capture of. */
			const UObject& ClientRecords = *FindRecords(ClientProbe);
			struct FExpectedEntry
			{
				const ANSICHAR* VarName;
				const TCHAR* EntryName;
				const TCHAR* Value;
			};
			for (const FExpectedEntry& Entry : {
				FExpectedEntry{ "Record", TEXT("Record.Count"), TEXT("7") },
				FExpectedEntry{ "Record", TEXT("Record.Ratio"), TEXT("1.5") },
				FExpectedEntry{ "Record", TEXT("Record.Armed"), TEXT("true") },
				FExpectedEntry{ "Record", TEXT("Record.Mode"), TEXT("Active") },
				FExpectedEntry{ "Record", TEXT("Record.Inner.Level"), TEXT("7") },
				FExpectedEntry{ "Record", TEXT("Record.Inner.Core.Depth"), TEXT("7") },
				FExpectedEntry{ "Record", TEXT("Record.OptionalInner.Level"), TEXT("option{7}") },
				FExpectedEntry{ "Record", TEXT("Record.Nested"), TEXT("option{option{7}}") },
				FExpectedEntry{ "OptionalRecord", TEXT("OptionalRecord.Count"), TEXT("option{7}") },
				FExpectedEntry{ "OptionalRecord", TEXT("OptionalRecord.Mode"), TEXT("option{Active}") },
				FExpectedEntry{ "OptionalRecord", TEXT("OptionalRecord.Inner.Level"), TEXT("option{7}") },
				FExpectedEntry{ "OptionalRecord", TEXT("OptionalRecord.OptionalInner.Level"), TEXT("option{option{7}}") },
				FExpectedEntry{ "DoubleRecord", TEXT("DoubleRecord.Count"), TEXT("option{option{7}}") },
				FExpectedEntry{ "DoubleRecord", TEXT("DoubleRecord.Inner.Core.Depth"), TEXT("option{option{7}}") } })
			{
				TestEqual(FString::Printf(TEXT("the client's newest capture of the Records object holds %s"), Entry.EntryName), ReadCapturedVarText(ClientRecords, Entry.EntryName), FString(Entry.Value));
				TestEqual(FString::Printf(TEXT("and the live value of %s reads the same"), Entry.EntryName), ReadLiveVarText(ClientRecords, Entry.VarName, Entry.EntryName), FString(Entry.Value));
			}

			const FString CapturedTarget = ReadCapturedVarText(ClientRecords, TEXT("Record.Target"));
			TestTrue(FString::Printf(TEXT("the capture holds Record's Target set to an object (read \"%s\")"), *CapturedTarget), CapturedTarget.StartsWith(TEXT("option{")) && CapturedTarget != TEXT("option{None}"));
			TestEqual(TEXT("and the live value of Record.Target reads the same"), ReadLiveVarText(ClientRecords, "Record", TEXT("Record.Target")), CapturedTarget);
#endif // WITH_CHAOS_VISUAL_DEBUGGER
		});

		It("a struct member the server changes reaches the client and is what a correction restores", [this]()
		{
			if (!SetRecordsOnServerAndFollow())
			{
				return;
			}

			/**
			 * One part of the struct vars per payload: the changed part is then all the client mispredicted, so the client follows only when two
			 * values of that part compare by what they hold. The rest keeps what the server first set.
			 */
			FPredictsVarTypesRecords Expected = FPredictsVarTypesRecords::AllHolding(ServerSetRecord());
			Expected.Record.GetValue().Count = 8;
			if (!ChangeRecordsOnServerAndFollow(TEXT("Record.Count"), [](verse::predicts_var_types_probe& Probe) { Probe.ChangeRecordCountOnServer(verse::FExecutionContext::GetActiveContext()); }, Expected))
			{
				return;
			}
			Expected.Record.GetValue().Depth = 8;
			if (!ChangeRecordsOnServerAndFollow(TEXT("Record.Inner.Core.Depth"), [](verse::predicts_var_types_probe& Probe) { Probe.ChangeRecordDepthOnServer(verse::FExecutionContext::GetActiveContext()); }, Expected))
			{
				return;
			}
			Expected.Record.GetValue().OptionalLevel = 8;
			if (!ChangeRecordsOnServerAndFollow(TEXT("Record.OptionalInner"), [](verse::predicts_var_types_probe& Probe) { Probe.ChangeRecordOptionalInnerOnServer(verse::FExecutionContext::GetActiveContext()); }, Expected))
			{
				return;
			}

			/** The options inside Record.Nested and inside DoubleRecord go unset while the ones around them stay set, which is not either var going unset: the corrections below have to put back exactly that. */
			Expected.Record.GetValue().Nested = FPredictsVarTypesOptions::MakeNested(TOptional<int64>());
			if (!ChangeRecordsOnServerAndFollow(TEXT("Record.Nested"), [](verse::predicts_var_types_probe& Probe) { Probe.UnsetRecordNestedInnerOnServer(verse::FExecutionContext::GetActiveContext()); }, Expected))
			{
				return;
			}
			Expected.Double.Emplace(TOptional<FPredictsVarTypesRecord>());
			if (!ChangeRecordsOnServerAndFollow(TEXT("DoubleRecord"), [](verse::predicts_var_types_probe& Probe) { Probe.UnsetDoubleRecordInnerOnServer(verse::FExecutionContext::GetActiveContext()); }, Expected))
			{
				return;
			}

			/** A correction puts back the server state the client's var source holds: had the source kept the structs it first received, what the server first set would come back. Every member of the client's struct differs from the server's, in Record and inside the set options. */
			if (!ClientRecordChangeIsCorrectedTo(Expected))
			{
				return;
			}

			/** Options the client unset are set again, to what the server's hold. */
			if (!ClientUnsetIsCorrectedTo(Expected))
			{
				return;
			}
			TestTrue(TEXT("the struct vars kept the server's members on the client after every later frame"), HoldsWhileServerNudges([this, &Expected]() { return ReadRecords(ClientProbe) == Expected; }));

			const TOptional<FPredictsVarTypesRecord> ServerRecord = ReadRecord(ServerProbe);
			TestTrue(TEXT("the server's Record holds the parts it changed"), ServerRecord.IsSet() && ServerRecord.GetValue().Count == 8 && ServerRecord.GetValue().Depth == 8 && ServerRecord.GetValue().OptionalLevel == TOptional<int64>(8));
		});

		It("a struct only the client changes goes back to the server's members", [this]()
		{
#if WITH_CHAOS_VISUAL_DEBUGGER
			const UObject& ClientRecords = *FindRecords(ClientProbe);
			TestEqual(TEXT("the client's newest capture of the Records object holds the Count of the unset OptionalRecord as unset"), ReadCapturedVarText(ClientRecords, TEXT("OptionalRecord.Count")), FString(TEXT("false")));
			TestEqual(TEXT("and its live value reads the same"), ReadLiveVarText(ClientRecords, "OptionalRecord", TEXT("OptionalRecord.Count")), FString(TEXT("false")));
#endif // WITH_CHAOS_VISUAL_DEBUGGER

			/** The server's payload carries the cleared flag alone; Record's members, and OptionalRecord and DoubleRecord unset where the client had set them, come back from the server state the client's var source holds. */
			ClientRecordChangeIsCorrectedTo(DefaultRecords());
			TestTrue(TEXT("the server's structs never changed"), RecordsAtDefault(ServerProbe));
		});

		It("a set option inside a struct whose object is garbage is restored unset and stays unset", [this]()
		{
			TestGarbageRecordTargetRestoresUnset(/*bCollectGarbage*/ false);
		});

		It("a set option inside a struct whose object is collected is restored unset and stays unset", [this]()
		{
			TestGarbageRecordTargetRestoresUnset(/*bCollectGarbage*/ true);
		});

		It("a struct with a member a capture cannot hold, itself or in a struct inside it, is not cached and follows the server through the stock write", [this]()
		{
			CallOn(Fixture.ServerContext.World, [this]() { ServerProbe->SetLabelsOnServer(verse::FExecutionContext::GetActiveContext()); });
			const bool bFollowed = Fixture.TickUntil([this]() { return ReadStructVarCount(ClientProbe, "Label") == TOptional<int64>(7) && ReadStructVarCount(ClientProbe, "Tagged") == TOptional<int64>(7); }, MaxCorrectionTicks);
			TestTrue(FString::Printf(TEXT("the client's Label and Tagged hold the Count the server set within %d frames"), MaxCorrectionTicks), bFollowed);

#if WITH_CHAOS_VISUAL_DEBUGGER
			/** The visual debugger decodes a capture by the list of vars the client caches of the object. */
			const UObject& ClientRecords = *FindRecords(ClientProbe);
			TestEqual(TEXT("the vars the client caches of the Records object include Record"), ReadCapturedVarText(ClientRecords, TEXT("Record.Count")), FString(TEXT("0")));
			TestEqual(TEXT("and nothing of Label"), ReadCapturedVarText(ClientRecords, TEXT("Label.Count")), FString());
			TestEqual(TEXT("and nothing of Tagged, not the Count that could be held either"), ReadCapturedVarText(ClientRecords, TEXT("Tagged.Count")), FString());
#endif // WITH_CHAOS_VISUAL_DEBUGGER
		});

		It("a rotation, which replicates as one native value, and a transform, which holds one, reach the client and are what a correction restores", [this]()
		{
			auto&& MatchesServer = [this]() { return ClientStructVarMatchesServer("Turn") && ClientStructVarMatchesServer("Place"); };
			if (!TestTrue(TEXT("Turn and Place are struct vars that start alike on the server and the client"), MatchesServer()))
			{
				return;
			}

			CallOn(Fixture.ServerContext.World, [this]() { ServerProbe->SetSpatialOnServer(verse::FExecutionContext::GetActiveContext()); });
			if (!TestTrue(FString::Printf(TEXT("the client's Turn and Place hold what the server set within %d frames"), MaxCorrectionTicks), Fixture.TickUntil(MatchesServer, MaxCorrectionTicks)))
			{
				return;
			}

			/** The rotation inside Place alone: all the client mispredicted is a quaternion, so it follows only when two of those compare by their components. */
			CallOn(Fixture.ServerContext.World, [this]() { ServerProbe->TurnPlaceOnServer(verse::FExecutionContext::GetActiveContext()); });
			if (!TestTrue(FString::Printf(TEXT("the client's Place holds the rotation the server changed inside it within %d frames"), MaxCorrectionTicks), Fixture.TickUntil(MatchesServer, MaxCorrectionTicks)))
			{
				return;
			}

			ClientResims = 0;
			TestTrue(TEXT("Turn and Place kept the server's values on the client after every frame"), HoldsWhileServerNudges(MatchesServer));
			TestTrue(TEXT("the client rewound and replayed frames while they were watched"), ClientResims > 0);

#if WITH_CHAOS_VISUAL_DEBUGGER
			/** The visual debugger's copy of the capture rule lists a native value's properties as the var source does: a capture with both vars in it decodes, down to the quaternion's components. */
			const UObject& ClientRecords = *FindRecords(ClientProbe);
			TestEqual(TEXT("the client's newest capture of the Records object holds Place's Translation"), ReadCapturedVarText(ClientRecords, TEXT("Place.Translation.Up")), FString(TEXT("3.0")));
			TestFalse(TEXT("and a component of Turn's quaternion"), ReadCapturedVarText(ClientRecords, TEXT("Turn.Quaternion.W")).IsEmpty());
			TestFalse(TEXT("and a component of the quaternion inside Place"), ReadCapturedVarText(ClientRecords, TEXT("Place.Rotation.Quaternion.W")).IsEmpty());
#endif // WITH_CHAOS_VISUAL_DEBUGGER

			/** The server's payload carries the cleared flag alone: Turn and Place come back from the server state the client's var source holds, which it holds only of a var it caches. */
			SetClientChangesRecords(true);
			const bool bChanged = Fixture.TickUntil([this]() { return !ClientStructVarMatchesServer("Turn") && !ClientStructVarMatchesServer("Place"); }, MaxClientChangeTicks);
			if (!TestTrue(FString::Printf(TEXT("the client's handler put its own values in Turn and Place within %d frames"), MaxClientChangeTicks), bChanged))
			{
				return;
			}
			SetClientChangesRecords(false);
			TestTrue(FString::Printf(TEXT("the client's Turn and Place hold the server's again within %d frames of its handler leaving them alone"), MaxCorrectionTicks), Fixture.TickUntil(MatchesServer, MaxCorrectionTicks));
		});
	});

	/** Fixed Tick alone: Variable Tick runs the frame a state was received in as two parts, and a handler that switches the structs on every run then ends a switch off the server. */
	DefineForCadenceMode(UE::Cadence::Tests::ECadenceMode::FixedTick, [this]()
	{
		It("a struct both sides switch on every run compares equal to the server's, and the client ends on the struct the server stopped on", [this]()
		{
			if (!SetRecordsOnServerAndFollow())
			{
				return;
			}

			/** Both sides switch the vars between the same two structs on every run, so the server sends real changes and each one lands on a prediction that made the same change. The client starts later than the server, by the frames the flag took to arrive, so the counters are reset only after that has been corrected. */
			CallOn(Fixture.ServerContext.World, [this]() { ServerProbe->SetStepRecords(verse::FExecutionContext::GetActiveContext(), true); });
			Fixture.Tick(MaxCorrectionTicks);
			RecordsCompares = 0;
			RecordsMismatches = 0;
			Fixture.Tick(NumNudges * TicksPerNudge);
			TestTrue(FString::Printf(TEXT("the client compared structs the server changed with its predictions of the same change (%d compares)"), RecordsCompares), RecordsCompares > 0);
			TestEqual(TEXT("and every one of them matched its prediction"), RecordsMismatches, 0);

			/** Once both sides have stopped, the client holds whichever of the two structs the server stopped on. */
			CallOn(Fixture.ServerContext.World, [this]() { ServerProbe->SetStepRecords(verse::FExecutionContext::GetActiveContext(), false); });
			Fixture.Tick(MaxCorrectionTicks);
			auto&& HoldsStepped = [this]()
			{
				const int64 ServerCount = ReadRecords(ServerProbe).Record.Get(FPredictsVarTypesRecord()).Count;
				return (ServerCount == 21 || ServerCount == 22) && ReadRecords(ClientProbe) == FPredictsVarTypesRecords::AllHolding(SteppedRecord(ServerCount));
			};
			TestTrue(FString::Printf(TEXT("the client's struct vars hold the struct the server stopped on once both sides stopped (the client holds %s)"), *ReadRecords(ClientProbe).ToString()), HoldsForTicks(TicksPerNudge, HoldsStepped));
		});
	});
}

} // namespace CadenceSceneGraphTests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
