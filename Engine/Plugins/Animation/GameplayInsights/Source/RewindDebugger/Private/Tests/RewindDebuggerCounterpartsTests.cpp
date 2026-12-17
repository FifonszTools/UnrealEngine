// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "IGameplayProvider.h"
#include "ObjectTrace.h"
#include "RewindDebuggerCounterparts.h"
#include "Styling/SlateIconFinder.h"

namespace UE::RewindDebugger::Tests
{

/**
 * Minimal IGameplayProvider stand-in holding a hand-built recording.
 * Only the handful of queries the counterpart matcher actually issues are implemented; everything else asserts.
 * One exception: the provider lock and access checks are no-ops, the matcher running with the lock already held.
 */
class FFakeGameplayProvider : public IGameplayProvider
{
public:
	/** Registers a world. Worlds are not also registered as objects, the matcher only ever comparing world ids and never resolving a world's FObjectInfo. */
	void AddWorld(const uint64 WorldId, const FWorldInfo::ENetMode NetMode, const FWorldInfo::EType Type = FWorldInfo::EType::PIE)
	{
		FWorldInfo& World = Worlds.Add(WorldId);
		World.Id = WorldId;
		World.Type = Type;
		World.NetMode = NetMode;
	}

	/** Registers an object alive for the whole recording - actors, SceneGraph entities, and components all register through it. */
	void AddActor(const uint64 ObjectId, const uint64 WorldId, const uint64 ClassId, const TCHAR* Name, const TCHAR* PathName)
	{
		Objects.Add(ObjectId, {::RewindDebugger::FObjectId(ObjectId), ::RewindDebugger::FObjectId(WorldId), ClassId, Name, PathName, EObjectInfoFlags::None});
		ObjectWorlds.Add(ObjectId, WorldId);
		DeathTimes.Add(ObjectId, TNumericLimits<double>::Max());
	}

	/** Marks a class as neither an actor nor a SceneGraph entity, so IsSubClassOf rejects it for both base classes. */
	void AddNonActorClass(const uint64 ClassId)
	{
		NonActorClassIds.Add(ClassId);
	}

	/** Marks a class as deriving from /Script/Entity.BaseEntity (and not AActor), and exposes the BaseEntity class row in the recording. */
	void AddEntityClass(const uint64 ClassId)
	{
		EntityClassIds.Add(ClassId);
		bHasBaseEntityClass = true;
	}

	/** Controls whether the recording contains a traced /Script/Engine.Actor class row. */
	void SetHasActorClass(const bool bInHasActorClass)
	{
		bHasActorClass = bInHasActorClass;
	}

	/** Controls whether the recording contains a traced /Script/Entity.BaseEntity class row. */
	void SetHasBaseEntityClass(const bool bInHasBaseEntityClass)
	{
		bHasBaseEntityClass = bInHasBaseEntityClass;
	}

	/** Ends an actor's life, so an enumeration of any later point no longer yields it while one of an earlier point still does. */
	void KillActor(const uint64 ObjectId, const double DeathTime)
	{
		DeathTimes.Add(ObjectId, DeathTime);
	}

	/**
	 * Assigns a replication identity, dropping any pairing the object already had the way FGameplayProvider::AppendObjectNetId does.
	 * 0 is asserted against rather than silently refused as the real provider does: a test registering it is a bug in the test.
	 */
	void SetNetId(const uint64 ObjectId, const uint64 NetId)
	{
		check(NetId != 0);

		if (const uint64* ExistingNetId = ObjectNetIds.Find(ObjectId))
		{
			NetIdObjects.RemoveSingle(*ExistingNetId, ObjectId);
		}

		ObjectNetIds.Add(ObjectId, NetId);
		NetIdObjects.AddUnique(NetId, ObjectId);
	}

	//~ Begin the queries the matcher actually issues.
	virtual const FClassInfo* FindClassInfo(const TCHAR* InClassPath) const override
	{
		if (FCString::Strcmp(InClassPath, ActorClass.PathName) == 0)
		{
			return bHasActorClass ? &ActorClass : nullptr;
		}
		if (FCString::Strcmp(InClassPath, BaseEntityClass.PathName) == 0)
		{
			return bHasBaseEntityClass ? &BaseEntityClass : nullptr;
		}

		// Assert on any unexpected path so new provider lookups do not go unnoticed.
		checkf(false, TEXT("Unexpected FindClassInfo path '%s'"), InClassPath);
		return nullptr;
	}

	virtual bool IsSubClassOf(uint64 InSubClassId, uint64 InParentClassId) const override
	{
		// Models the matcher's two base-class checks with strict disjointness between actors, SceneGraph entities, and other classes.
		if (InParentClassId == ActorClassId)
		{
			return InSubClassId == ActorClassId
				|| (!NonActorClassIds.Contains(InSubClassId)
					&& InSubClassId != BaseEntityClassId
					&& !EntityClassIds.Contains(InSubClassId));
		}
		if (InParentClassId == BaseEntityClassId)
		{
			return InSubClassId == BaseEntityClassId || EntityClassIds.Contains(InSubClassId);
		}

		checkf(false, TEXT("Unexpected IsSubClassOf parent class id %llu"), InParentClassId);
		return false;
	}

	virtual const FObjectInfo* FindObjectInfo(const ::RewindDebugger::FObjectId& InObjectId) const override
	{
		return Objects.Find(InObjectId.GetMainId());
	}

	// Both overloads are pure in the interface, so the id-taking one is forwarded explicitly; this is the one the matcher calls.
	virtual const FObjectInfo* FindObjectInfo(const uint64 InObjectId) const override
	{
		return FindObjectInfo(::RewindDebugger::FObjectId(InObjectId));
	}

	virtual const FWorldInfo* FindWorldInfoFromObject(uint64 InObjectId) const override
	{
		const uint64* WorldId = ObjectWorlds.Find(InObjectId);
		return WorldId != nullptr ? Worlds.Find(*WorldId) : nullptr;
	}

	virtual void EnumerateObjects(double StartTime, double EndTime, TFunctionRef<void(const FObjectInfo&)> Callback) const override
	{
		// Only the death half of a lifetime is modelled, and only the start of the window is read: an actor is alive from the beginning of the recording until KillActor's time.
		// Enough to catch a matcher that widens the window past a death, not one that queries too early.
		for (const TPair<uint64, FObjectInfo>& Pair : Objects)
		{
			const double* DeathTime = DeathTimes.Find(Pair.Key);
			if (DeathTime != nullptr && StartTime < *DeathTime)
			{
				Callback(Pair.Value);
			}
		}
	}

	virtual uint64 GetObjectNetId(uint64 InObjectId) const override
	{
		const uint64* NetId = ObjectNetIds.Find(InObjectId);
		return NetId != nullptr ? *NetId : 0;
	}

	virtual void EnumerateWorlds(TFunctionRef<void(const FWorldInfo&)> Callback) const override
	{
		// The matcher counts worlds to disqualify a single-world recording before it enumerates any objects.
		for (const TPair<uint64, FWorldInfo>& Pair : Worlds)
		{
			Callback(Pair.Value);
		}
	}

	virtual void EnumerateObjectsWithNetId(uint64 InNetId, TFunctionRef<void(uint64 ObjectId)> Callback) const override
	{
		// Spans the whole recording, dead objects included, matching the real provider's documented contract.
		TArray<uint64> Found;
		NetIdObjects.MultiFind(InNetId, Found);
		for (const uint64 ObjectId : Found)
		{
			Callback(ObjectId);
		}
	}

	//~ End the queries the matcher actually issues.

	//~ The matcher runs with the provider lock already held, so these are never reached through it.
	virtual void BeginRead() const override {}
	virtual void EndRead() const override {}
	virtual void ReadAccessCheck() const override {}
	virtual void BeginEdit() const override {}
	virtual void EndEdit() const override {}
	virtual void EditAccessCheck() const override {}

	//~ Unused by the matcher; each asserts rather than inventing a value that would let a new dependency go unnoticed.
	//~ check only fires where DO_CHECK is on, so the reference-returning overloads still return something that exists.
	virtual bool ReadObjectEventsTimeline(const ::RewindDebugger::FObjectId&, TFunctionRef<void(const ObjectEventsTimeline&)>) const override { check(false); return false; }
	virtual bool ReadObjectEvent(const ::RewindDebugger::FObjectId&, uint64, TFunctionRef<void(const FObjectEventMessage&)>) const override { check(false); return false; }
	virtual bool ReadObjectPropertiesTimeline(uint64, TFunctionRef<void(const ObjectPropertiesTimeline&)>) const override { check(false); return false; }
	virtual bool ReadObjectPropertiesStorage(uint64, const FObjectPropertiesMessage&,
		TFunctionRef<void(const TConstArrayView<FObjectPropertyValue>&)>) const override { check(false); return false; }
	virtual void EnumerateObjectPropertyValues(uint64, const FObjectPropertiesMessage&, TFunctionRef<void(const FObjectPropertyValue&)>) const override { check(false); }
	virtual void EnumerateObjects(TFunctionRef<void(const FObjectInfo&)>) const override { check(false); }
	virtual const FObjectPropertyValue* FindPropertyValueFromStorageIndex(uint64, int64) const override { check(false); return nullptr; }
	virtual const FClassInfo* FindClassInfo(uint64) const override { check(false); return nullptr; }
	virtual const UStruct* FindType(uint64, bool) const override { check(false); return nullptr; }
	virtual const FWorldInfo* FindWorldInfo(uint64) const override { check(false); return nullptr; }
	virtual bool IsWorld(uint64) const override { check(false); return false; }
	virtual const FClassInfo& GetClassInfo(uint64) const override { check(false); return ActorClass; }
	virtual const FClassInfo& GetClassInfoFromObject(uint64) const override { check(false); return ActorClass; }
	virtual const FObjectInfo& GetObjectInfo(const ::RewindDebugger::FObjectId& Id) const override { return GetObjectInfo(Id.GetMainId()); }
	virtual const FObjectInfo& GetObjectInfo(const uint64 InObjectId) const override
	{
		check(false);
		const FObjectInfo* Info = Objects.Find(InObjectId);
		return Info != nullptr ? *Info : UnknownObject;
	}
	virtual FOnObjectEndPlay& OnObjectEndPlay() override { check(false); return ObjectEndPlay; }
	virtual const TCHAR* GetPropertyName(uint32) const override { check(false); return nullptr; }
	virtual const RecordingInfoTimeline* GetRecordingInfo(uint32) const override { check(false); return nullptr; }
	virtual void ReadViewTimeline(TFunctionRef<void(const ViewTimeline&)>) const override { check(false); }
	virtual uint64 FindPossessingController(uint64, double) const override { check(false); return 0; }
	virtual void EnumerateSubobjects(const ::RewindDebugger::FObjectId&, TFunctionRef<void(const ::RewindDebugger::FObjectId&)>) const override { check(false); }
	virtual bool GetObjectTransform(uint64, double, double, FTransform&) const override { check(false); return false; }
	virtual TRange<double> GetObjectTraceLifetime(const ::RewindDebugger::FObjectId&) const override { check(false); return TRange<double>(0, 0); }
	virtual TRange<double> GetObjectRecordingLifetime(const ::RewindDebugger::FObjectId&) const override { check(false); return TRange<double>(0, 0); }
	virtual double GetRecordingDuration() const override { check(false); return 0.0; }
	virtual FSlateIcon FindIconForClass(uint64) const override { check(false); return FSlateIcon(); }

	static constexpr uint64 ActorClassId = 1000;
	static constexpr uint64 BaseEntityClassId = 1001;

private:
	// Named by GetObjectInfo for an id the fixture never registered, so the reference it returns still refers to something.
	static inline const FObjectInfo UnknownObject{::RewindDebugger::FObjectId(), ::RewindDebugger::FObjectId(), 0, nullptr, nullptr, EObjectInfoFlags::None};

	FClassInfo ActorClass{ActorClassId, 0, TEXT("Actor"), TEXT("/Script/Engine.Actor"), TEXT("Actor")};
	FClassInfo BaseEntityClass{BaseEntityClassId, 0, TEXT("BaseEntity"), TEXT("/Script/Entity.BaseEntity"), TEXT("BaseEntity")};
	bool bHasActorClass = true;
	bool bHasBaseEntityClass = false;
	TMap<uint64, FObjectInfo> Objects;
	TMap<uint64, uint64> ObjectWorlds;
	TMap<uint64, FWorldInfo> Worlds;
	TMap<uint64, double> DeathTimes;
	TSet<uint64> NonActorClassIds;
	TSet<uint64> EntityClassIds;
	TMap<uint64, uint64> ObjectNetIds;
	TMultiMap<uint64, uint64> NetIdObjects;
	FOnObjectEndPlay ObjectEndPlay;
};

// Worlds are numbered before objects so a world id is never mistaken for an object id when reading a failure.
static constexpr uint64 ServerWorldId = 1;
static constexpr uint64 ClientWorldId = 2;
static constexpr uint64 SecondClientWorldId = 3;
static constexpr uint64 EditorWorldId = 4;
static constexpr uint64 PawnClassId = 2000;
static constexpr uint64 OtherClassId = 2001;
static constexpr uint64 ComponentClassId = 2002;
static constexpr uint64 EntityClassId = 2003;
static constexpr double ScrubTime = 10.0;

/** Runs the matcher over one selected id and returns just the counterparts it appended. */
static TArray<uint64> RunMatcher(const FFakeGameplayProvider& Provider, const uint64 SelectedId)
{
	TArray<::RewindDebugger::FObjectId> ObjectIds;
	ObjectIds.Add(::RewindDebugger::FObjectId(SelectedId));

	AppendCounterpartsFromProvider(Provider, ScrubTime, ObjectIds);

	TArray<uint64> Counterparts;
	for (int32 Index = 1; Index < ObjectIds.Num(); ++Index)
	{
		Counterparts.Add(ObjectIds[Index].GetMainId());
	}

	return Counterparts;
}

} // namespace UE::RewindDebugger::Tests

// Covers the replication-identity matching and its staleness guards.
// This is the pairing the AIController visual-log case depends on: the identity names an actor rather than inferring it.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRewindDebuggerCounterpartNetIdTest, "System.RewindDebugger.Counterparts.ReplicationIdentity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRewindDebuggerCounterpartNetIdTest::RunTest(const FString& Parameters)
{
	using namespace UE::RewindDebugger::Tests;

	// Differently-named copies of a replicated pawn pair on replication id alone.
	// This is the reported bug: the client names its copy independently, so nothing but the shared identity can connect the two.
	{
		FFakeGameplayProvider Provider;
		Provider.AddWorld(ServerWorldId, FWorldInfo::ENetMode::DedicatedServer);
		Provider.AddWorld(ClientWorldId, FWorldInfo::ENetMode::Client);
		Provider.AddActor(10, ServerWorldId, PawnClassId, TEXT("AIPawn_Descriptor_0"), nullptr);
		Provider.AddActor(11, ClientWorldId, PawnClassId, TEXT("AIPawn_7"), nullptr);
		Provider.SetNetId(10, 500);
		Provider.SetNetId(11, 500);

		const TArray<uint64> Counterparts = RunMatcher(Provider, 11);
		if (TestEqual(TEXT("client selection resolves to exactly one counterpart"), Counterparts.Num(), 1))
		{
			TestEqual(TEXT("counterpart is the server copy despite the distance"), Counterparts[0], static_cast<uint64>(10));
		}
	}

	// A recycled identity whose original owner is dead must not pair; the reverse map keeps dead entries, so rejecting them is the matcher's job.
	// Also pins the scrub time: the owner dies before it, so a matcher asking about the whole recording would pair them.
	{
		FFakeGameplayProvider Provider;
		Provider.AddWorld(ServerWorldId, FWorldInfo::ENetMode::DedicatedServer);
		Provider.AddWorld(ClientWorldId, FWorldInfo::ENetMode::Client);
		Provider.AddActor(20, ServerWorldId, PawnClassId, TEXT("DeadPawn"), nullptr);
		Provider.AddActor(21, ClientWorldId, PawnClassId, TEXT("LivePawn"), nullptr);
		Provider.SetNetId(20, 600);
		Provider.SetNetId(21, 600);
		Provider.KillActor(20, ScrubTime - 1.0);

		const TArray<uint64> Counterparts = RunMatcher(Provider, 21);
		TestEqual(TEXT("a dead object is not paired even when it shares a replication id"), Counterparts.Num(), 0);
	}

	// Identities issued by the two replication systems must not be confused: both number objects from zero, so raw values collide constantly.
	{
		FFakeGameplayProvider Provider;
		Provider.AddWorld(ServerWorldId, FWorldInfo::ENetMode::DedicatedServer);
		Provider.AddWorld(ClientWorldId, FWorldInfo::ENetMode::Client);
		Provider.AddActor(160, ServerWorldId, PawnClassId, TEXT("LegacyDriverPawn"), nullptr);
		Provider.AddActor(161, ClientWorldId, PawnClassId, TEXT("IrisDriverPawn"), nullptr);

		constexpr uint64 SharedRawValue = 12;
		Provider.SetNetId(160, UE::ObjectTrace::MakeObjectNetId(UE::ObjectTrace::ENetIdSpace::LegacyGuid, SharedRawValue));
		Provider.SetNetId(161, UE::ObjectTrace::MakeObjectNetId(UE::ObjectTrace::ENetIdSpace::IrisHandle, SharedRawValue));

		const TArray<uint64> Counterparts = RunMatcher(Provider, 161);
		TestEqual(TEXT("the same raw id from different replication systems does not pair"), Counterparts.Num(), 0);
	}

	// Two Iris-replicated copies pair on the tagged identity exactly as legacy ones do.
	{
		FFakeGameplayProvider Provider;
		Provider.AddWorld(ServerWorldId, FWorldInfo::ENetMode::DedicatedServer);
		Provider.AddWorld(ClientWorldId, FWorldInfo::ENetMode::Client);
		Provider.AddActor(170, ServerWorldId, PawnClassId, TEXT("ServerPawn"), nullptr);
		Provider.AddActor(171, ClientWorldId, PawnClassId, TEXT("ClientPawn_7"), nullptr);

		const uint64 IrisNetId = UE::ObjectTrace::MakeObjectNetId(UE::ObjectTrace::ENetIdSpace::IrisHandle, 4242);
		Provider.SetNetId(170, IrisNetId);
		Provider.SetNetId(171, IrisNetId);

		const TArray<uint64> Counterparts = RunMatcher(Provider, 171);
		if (TestEqual(TEXT("Iris-replicated copies pair on replication id"), Counterparts.Num(), 1))
		{
			TestEqual(TEXT("the Iris counterpart is the server copy"), Counterparts[0], static_cast<uint64>(170));
		}
	}

	// An identity reused by an unrelated class must not pair.
	// Pins the candidate pre-filter only: the differently-classed object never enters the candidate set, so the in-callback class comparison is not exercised here.
	{
		FFakeGameplayProvider Provider;
		Provider.AddWorld(ServerWorldId, FWorldInfo::ENetMode::DedicatedServer);
		Provider.AddWorld(ClientWorldId, FWorldInfo::ENetMode::Client);
		Provider.AddActor(30, ServerWorldId, OtherClassId, TEXT("SomethingElse"), nullptr);
		Provider.AddActor(31, ClientWorldId, PawnClassId, TEXT("LivePawn"), nullptr);
		Provider.SetNetId(30, 700);
		Provider.SetNetId(31, 700);

		const TArray<uint64> Counterparts = RunMatcher(Provider, 31);
		TestEqual(TEXT("a class mismatch rejects the replication-id hit"), Counterparts.Num(), 0);
	}

	// A single-world recording yields no counterpart.
	{
		FFakeGameplayProvider Provider;
		Provider.AddWorld(ServerWorldId, FWorldInfo::ENetMode::Standalone);
		Provider.AddActor(60, ServerWorldId, PawnClassId, TEXT("PawnA"), nullptr);
		Provider.AddActor(61, ServerWorldId, PawnClassId, TEXT("PawnB"), nullptr);
		Provider.SetNetId(60, 800);
		Provider.SetNetId(61, 800);

		const TArray<uint64> Counterparts = RunMatcher(Provider, 61);
		TestEqual(TEXT("a single-world recording yields no counterpart"), Counterparts.Num(), 0);
	}

	// Selecting the server copy with several clients connected yields exactly one counterpart, not one per client.
	// Which client it lands on is unspecified, so the assertion pins only the count and that it is a client copy.
	{
		FFakeGameplayProvider Provider;
		Provider.AddWorld(ServerWorldId, FWorldInfo::ENetMode::DedicatedServer);
		Provider.AddWorld(ClientWorldId, FWorldInfo::ENetMode::Client);
		Provider.AddWorld(SecondClientWorldId, FWorldInfo::ENetMode::Client);
		Provider.AddActor(140, ServerWorldId, PawnClassId, TEXT("ServerPawn"), nullptr);
		Provider.AddActor(141, ClientWorldId, PawnClassId, TEXT("Client1Pawn"), nullptr);
		Provider.AddActor(142, SecondClientWorldId, PawnClassId, TEXT("Client2Pawn"), nullptr);
		Provider.SetNetId(140, 900);
		Provider.SetNetId(141, 900);
		Provider.SetNetId(142, 900);

		const TArray<uint64> Counterparts = RunMatcher(Provider, 140);
		if (TestEqual(TEXT("selecting the server yields a single counterpart"), Counterparts.Num(), 1))
		{
			TestTrue(TEXT("the counterpart is one of the client copies"), Counterparts[0] == 141 || Counterparts[0] == 142);
		}
	}

	// No authority in the recording at all: two clients still pair with each other rather than resolving to nothing.
	{
		FFakeGameplayProvider Provider;
		Provider.AddWorld(ClientWorldId, FWorldInfo::ENetMode::Client);
		Provider.AddWorld(SecondClientWorldId, FWorldInfo::ENetMode::Client);
		Provider.AddActor(150, ClientWorldId, PawnClassId, TEXT("Client1Pawn"), nullptr);
		Provider.AddActor(151, SecondClientWorldId, PawnClassId, TEXT("Client2Pawn"), nullptr);
		Provider.SetNetId(150, 1000);
		Provider.SetNetId(151, 1000);

		const TArray<uint64> Counterparts = RunMatcher(Provider, 150);
		if (TestEqual(TEXT("two clients with no server still pair"), Counterparts.Num(), 1))
		{
			TestEqual(TEXT("the other client is the counterpart"), Counterparts[0], static_cast<uint64>(151));
		}
	}

	// With three worlds the server copy wins over another client's copy, which is the entire point of the feature.
	{
		FFakeGameplayProvider Provider;
		Provider.AddWorld(ServerWorldId, FWorldInfo::ENetMode::DedicatedServer);
		Provider.AddWorld(ClientWorldId, FWorldInfo::ENetMode::Client);
		Provider.AddWorld(SecondClientWorldId, FWorldInfo::ENetMode::Client);
		Provider.AddActor(40, ServerWorldId, PawnClassId, TEXT("ServerPawn"), nullptr);
		Provider.AddActor(41, ClientWorldId, PawnClassId, TEXT("Client1Pawn"), nullptr);
		Provider.AddActor(42, SecondClientWorldId, PawnClassId, TEXT("Client2Pawn"), nullptr);
		Provider.SetNetId(40, 800);
		Provider.SetNetId(41, 800);
		Provider.SetNetId(42, 800);

		const TArray<uint64> Counterparts = RunMatcher(Provider, 41);
		if (TestEqual(TEXT("only one counterpart is added"), Counterparts.Num(), 1))
		{
			TestEqual(TEXT("the authority copy is preferred over the other client"), Counterparts[0], static_cast<uint64>(40));
		}
	}

	return true;
}

// Covers the refusals: a selection the replication identity cannot resolve must yield no counterpart at all rather than a plausible guess,
// since a wrong extra root track is indistinguishable from a right one.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRewindDebuggerCounterpartRefusalTest, "System.RewindDebugger.Counterparts.Refusals",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRewindDebuggerCounterpartRefusalTest::RunTest(const FString& Parameters)
{
	using namespace UE::RewindDebugger::Tests;

	// A level-placed actor exists in every world under the same asset-derived name and stripped path, but a shared path is not an identity:
	// nothing distinguishes it from a spawn-order name collision between strangers, so without replication ids the pair is refused.
	{
		FFakeGameplayProvider Provider;
		Provider.AddWorld(ServerWorldId, FWorldInfo::ENetMode::DedicatedServer);
		Provider.AddWorld(ClientWorldId, FWorldInfo::ENetMode::Client);
		Provider.AddActor(50, ServerWorldId, PawnClassId, TEXT("Floor_0"), TEXT("/Game/Maps/UEDPIE_1_Test.Test:PersistentLevel.Floor_0"));
		Provider.AddActor(51, ClientWorldId, PawnClassId, TEXT("Floor_0"), TEXT("/Game/Maps/UEDPIE_2_Test.Test:PersistentLevel.Floor_0"));

		const TArray<uint64> Counterparts = RunMatcher(Provider, 51);
		TestEqual(TEXT("a shared path is not an identity, so a level-placed pair without ids is refused"), Counterparts.Num(), 0);
	}

	// One side lacking an identity is refused too, rather than guessed from the shared name.
	// This is the shape an untraced emission produces - a custom net factory, or trace filtering.
	{
		FFakeGameplayProvider Provider;
		Provider.AddWorld(ServerWorldId, FWorldInfo::ENetMode::DedicatedServer);
		Provider.AddWorld(ClientWorldId, FWorldInfo::ENetMode::Client);
		Provider.AddActor(110, ClientWorldId, PawnClassId, TEXT("Pawn_C_4"), TEXT("/Game/Maps/UEDPIE_2_Test.Test:PersistentLevel.Pawn_C_4"));
		Provider.AddActor(111, ServerWorldId, PawnClassId, TEXT("Pawn_C_4"), TEXT("/Game/Maps/UEDPIE_1_Test.Test:PersistentLevel.Pawn_C_4"));
		Provider.SetNetId(110, 2512);

		const TArray<uint64> Counterparts = RunMatcher(Provider, 110);
		TestEqual(TEXT("a candidate with no identity is not paired on its name"), Counterparts.Num(), 0);
	}

	// A colliding name in another world does not divert an identity match away from the true counterpart.
	{
		FFakeGameplayProvider Provider;
		Provider.AddWorld(ServerWorldId, FWorldInfo::ENetMode::DedicatedServer);
		Provider.AddWorld(ClientWorldId, FWorldInfo::ENetMode::Client);
		Provider.AddActor(90, ClientWorldId, PawnClassId, TEXT("Pawn_C_4"), TEXT("/Game/Maps/UEDPIE_2_Test.Test:PersistentLevel.Pawn_C_4"));
		Provider.AddActor(91, ServerWorldId, PawnClassId, TEXT("Pawn_C_4"), TEXT("/Game/Maps/UEDPIE_1_Test.Test:PersistentLevel.Pawn_C_4"));
		Provider.AddActor(92, ServerWorldId, PawnClassId, TEXT("Pawn_C_3"), TEXT("/Game/Maps/UEDPIE_1_Test.Test:PersistentLevel.Pawn_C_3"));
		Provider.SetNetId(90, 2512);
		Provider.SetNetId(91, 2716);
		Provider.SetNetId(92, 2512);

		const TArray<uint64> Counterparts = RunMatcher(Provider, 90);
		if (TestEqual(TEXT("the identity match is the only counterpart"), Counterparts.Num(), 1))
		{
			TestEqual(TEXT("the same-named object in the other world is not paired"), Counterparts[0], static_cast<uint64>(92));
		}
	}

	// An identity that finds no counterpart resolves to nothing; a colliding name does not stand in.
	{
		FFakeGameplayProvider Provider;
		Provider.AddWorld(ServerWorldId, FWorldInfo::ENetMode::DedicatedServer);
		Provider.AddWorld(ClientWorldId, FWorldInfo::ENetMode::Client);
		Provider.AddActor(100, ClientWorldId, PawnClassId, TEXT("Pawn_C_4"), TEXT("/Game/Maps/UEDPIE_2_Test.Test:PersistentLevel.Pawn_C_4"));
		Provider.AddActor(101, ServerWorldId, PawnClassId, TEXT("Pawn_C_4"), TEXT("/Game/Maps/UEDPIE_1_Test.Test:PersistentLevel.Pawn_C_4"));
		Provider.SetNetId(100, 2512);
		Provider.SetNetId(101, 2716);

		const TArray<uint64> Counterparts = RunMatcher(Provider, 100);
		TestEqual(TEXT("disagreeing replication identities do not pair"), Counterparts.Num(), 0);
	}

	// A lone same-class actor in another world that never replicated: uniqueness is not identity, so this resolves to nothing rather than guessing.
	{
		FFakeGameplayProvider Provider;
		Provider.AddWorld(ServerWorldId, FWorldInfo::ENetMode::DedicatedServer);
		Provider.AddWorld(ClientWorldId, FWorldInfo::ENetMode::Client);
		Provider.AddActor(70, ServerWorldId, PawnClassId, TEXT("A"), nullptr);
		Provider.AddActor(71, ClientWorldId, PawnClassId, TEXT("B"), nullptr);

		const TArray<uint64> Counterparts = RunMatcher(Provider, 71);
		TestEqual(TEXT("a sole unreplicated, non-level-placed candidate is not paired"), Counterparts.Num(), 0);
	}

	// Several such candidates likewise resolve to nothing.
	{
		FFakeGameplayProvider Provider;
		Provider.AddWorld(ServerWorldId, FWorldInfo::ENetMode::DedicatedServer);
		Provider.AddWorld(ClientWorldId, FWorldInfo::ENetMode::Client);
		Provider.AddActor(80, ServerWorldId, PawnClassId, TEXT("A"), nullptr);
		Provider.AddActor(81, ServerWorldId, PawnClassId, TEXT("B"), nullptr);
		Provider.AddActor(82, ClientWorldId, PawnClassId, TEXT("C"), nullptr);

		const TArray<uint64> Counterparts = RunMatcher(Provider, 82);
		TestEqual(TEXT("multiple unidentifiable candidates are not paired"), Counterparts.Num(), 0);
	}

	// The editor world does not count as a played world, so a single play world beside it still disqualifies the recording.
	// The two copies deliberately share an identity: every later check would pair them if the count included the editor world.
	{
		FFakeGameplayProvider Provider;
		Provider.AddWorld(ClientWorldId, FWorldInfo::ENetMode::Client);
		Provider.AddWorld(EditorWorldId, FWorldInfo::ENetMode::Standalone, FWorldInfo::EType::Editor);
		Provider.AddActor(120, ClientWorldId, PawnClassId, TEXT("Floor_0"), nullptr);
		Provider.AddActor(121, EditorWorldId, PawnClassId, TEXT("Floor_0"), nullptr);
		Provider.SetNetId(120, 3100);
		Provider.SetNetId(121, 3100);

		const TArray<uint64> Counterparts = RunMatcher(Provider, 120);
		TestEqual(TEXT("one play world beside the editor world yields no counterpart"), Counterparts.Num(), 0);
	}

	// A candidate in an editor world is refused even on an identity match, having no connection the selection could be the other end of.
	// The empty second play world only lifts the recording past the world count.
	{
		FFakeGameplayProvider Provider;
		Provider.AddWorld(ServerWorldId, FWorldInfo::ENetMode::DedicatedServer);
		Provider.AddWorld(ClientWorldId, FWorldInfo::ENetMode::Client);
		Provider.AddWorld(EditorWorldId, FWorldInfo::ENetMode::Standalone, FWorldInfo::EType::Editor);
		Provider.AddActor(130, ClientWorldId, PawnClassId, TEXT("Pawn_C_0"), nullptr);
		Provider.AddActor(131, EditorWorldId, PawnClassId, TEXT("Pawn_C_0"), nullptr);
		Provider.SetNetId(130, 3200);
		Provider.SetNetId(131, 3200);

		const TArray<uint64> Counterparts = RunMatcher(Provider, 130);
		TestEqual(TEXT("an editor-world candidate is not a counterpart"), Counterparts.Num(), 0);
	}

	// A same-class sibling in the SAME world is never a counterpart, even under a recycled identity.
	// The server world is registered but left empty so the world count clears the early-out.
	{
		FFakeGameplayProvider Provider;
		Provider.AddWorld(ClientWorldId, FWorldInfo::ENetMode::Client);
		Provider.AddWorld(ServerWorldId, FWorldInfo::ENetMode::DedicatedServer);
		Provider.AddActor(90, ClientWorldId, PawnClassId, TEXT("Floor_0"), nullptr);
		Provider.AddActor(91, ClientWorldId, PawnClassId, TEXT("Floor_0"), nullptr);
		Provider.SetNetId(90, 3300);
		Provider.SetNetId(91, 3300);

		const TArray<uint64> Counterparts = RunMatcher(Provider, 91);
		TestEqual(TEXT("a sibling in the same world is not a counterpart"), Counterparts.Num(), 0);
	}

	// A component selection is ignored outright; components arrive as children of the actor's track.
	{
		FFakeGameplayProvider Provider;
		Provider.AddWorld(ServerWorldId, FWorldInfo::ENetMode::DedicatedServer);
		Provider.AddWorld(ClientWorldId, FWorldInfo::ENetMode::Client);
		Provider.AddNonActorClass(ComponentClassId);
		Provider.AddActor(100, ServerWorldId, ComponentClassId, TEXT("MeshComponent"), TEXT("/Game/Maps/UEDPIE_1_Test.Test:PersistentLevel.Floor_0.MeshComponent"));
		Provider.AddActor(101, ClientWorldId, ComponentClassId, TEXT("MeshComponent"), TEXT("/Game/Maps/UEDPIE_2_Test.Test:PersistentLevel.Floor_0.MeshComponent"));

		const TArray<uint64> Counterparts = RunMatcher(Provider, 101);
		TestEqual(TEXT("a component selection produces no counterpart"), Counterparts.Num(), 0);
	}

	return true;
}

// Covers SceneGraph entities (/Script/Entity.BaseEntity), which derive from UObject rather than AActor.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRewindDebuggerCounterpartSceneGraphEntityTest, "System.RewindDebugger.Counterparts.SceneGraphEntities",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRewindDebuggerCounterpartSceneGraphEntityTest::RunTest(const FString& Parameters)
{
	using namespace UE::RewindDebugger::Tests;

	// A client-selected SceneGraph entity pairs with its server copy on its Iris replication id, preferring authority over a second client.
	{
		FFakeGameplayProvider Provider;
		Provider.AddWorld(ServerWorldId, FWorldInfo::ENetMode::DedicatedServer);
		Provider.AddWorld(ClientWorldId, FWorldInfo::ENetMode::Client);
		Provider.AddWorld(SecondClientWorldId, FWorldInfo::ENetMode::Client);
		Provider.AddEntityClass(EntityClassId);
		Provider.AddActor(200, ServerWorldId, EntityClassId, TEXT("ServerEntity"), nullptr);
		Provider.AddActor(201, ClientWorldId, EntityClassId, TEXT("Client1Entity"), nullptr);
		Provider.AddActor(202, SecondClientWorldId, EntityClassId, TEXT("Client2Entity"), nullptr);

		const uint64 IrisNetId = UE::ObjectTrace::MakeObjectNetId(UE::ObjectTrace::ENetIdSpace::IrisHandle, 5100);
		Provider.SetNetId(200, IrisNetId);
		Provider.SetNetId(201, IrisNetId);
		Provider.SetNetId(202, IrisNetId);

		const TArray<uint64> Counterparts = RunMatcher(Provider, 201);
		if (TestEqual(TEXT("client SceneGraph entity resolves to one counterpart"), Counterparts.Num(), 1))
		{
			TestEqual(TEXT("authority copy is preferred over the other client"), Counterparts[0], static_cast<uint64>(200));
		}
	}

	// A recording where only /Script/Entity.BaseEntity was traced (no AActor class row) still matches SceneGraph entities.
	{
		FFakeGameplayProvider Provider;
		Provider.SetHasActorClass(false);
		Provider.AddWorld(ServerWorldId, FWorldInfo::ENetMode::DedicatedServer);
		Provider.AddWorld(ClientWorldId, FWorldInfo::ENetMode::Client);
		Provider.AddEntityClass(EntityClassId);
		Provider.AddActor(210, ServerWorldId, EntityClassId, TEXT("ServerEntity"), nullptr);
		Provider.AddActor(211, ClientWorldId, EntityClassId, TEXT("ClientEntity"), nullptr);

		const uint64 IrisNetId = UE::ObjectTrace::MakeObjectNetId(UE::ObjectTrace::ENetIdSpace::IrisHandle, 5200);
		Provider.SetNetId(210, IrisNetId);
		Provider.SetNetId(211, IrisNetId);

		const TArray<uint64> Counterparts = RunMatcher(Provider, 211);
		if (TestEqual(TEXT("entity-only recording without AActor resolves to one counterpart"), Counterparts.Num(), 1))
		{
			TestEqual(TEXT("counterpart is the server entity"), Counterparts[0], static_cast<uint64>(210));
		}
	}

	// A mixed selection holding an actor and a SceneGraph entity resolves counterparts for both, preserving selection order.
	{
		FFakeGameplayProvider Provider;
		Provider.AddWorld(ServerWorldId, FWorldInfo::ENetMode::DedicatedServer);
		Provider.AddWorld(ClientWorldId, FWorldInfo::ENetMode::Client);
		Provider.AddEntityClass(EntityClassId);
		Provider.AddActor(220, ServerWorldId, PawnClassId, TEXT("ServerPawn"), nullptr);
		Provider.AddActor(221, ClientWorldId, PawnClassId, TEXT("ClientPawn"), nullptr);
		Provider.AddActor(222, ServerWorldId, EntityClassId, TEXT("ServerEntity"), nullptr);
		Provider.AddActor(223, ClientWorldId, EntityClassId, TEXT("ClientEntity"), nullptr);

		// Share one net id across both classes so both enter Candidates and exercise the in-callback class guard.
		const uint64 SharedNetId = UE::ObjectTrace::MakeObjectNetId(UE::ObjectTrace::ENetIdSpace::IrisHandle, 5300);
		Provider.SetNetId(220, SharedNetId);
		Provider.SetNetId(221, SharedNetId);
		Provider.SetNetId(222, SharedNetId);
		Provider.SetNetId(223, SharedNetId);

		TArray<::RewindDebugger::FObjectId> ObjectIds;
		ObjectIds.Add(::RewindDebugger::FObjectId(221));
		ObjectIds.Add(::RewindDebugger::FObjectId(223));
		UE::RewindDebugger::AppendCounterpartsFromProvider(Provider, ScrubTime, ObjectIds);

		if (TestEqual(TEXT("mixed actor and entity selection yields two counterparts"), ObjectIds.Num(), 4))
		{
			TestEqual(TEXT("first selected id stays first"), ObjectIds[0].GetMainId(), static_cast<uint64>(221));
			TestEqual(TEXT("second selected id stays second"), ObjectIds[1].GetMainId(), static_cast<uint64>(223));
			TestEqual(TEXT("actor pairs only with the server actor"), ObjectIds[2].GetMainId(), static_cast<uint64>(220));
			TestEqual(TEXT("entity pairs only with the server entity"), ObjectIds[3].GetMainId(), static_cast<uint64>(222));
		}
	}

	// A replicated component is refused even when /Script/Entity.BaseEntity is traced.
	{
		FFakeGameplayProvider Provider;
		Provider.AddWorld(ServerWorldId, FWorldInfo::ENetMode::DedicatedServer);
		Provider.AddWorld(ClientWorldId, FWorldInfo::ENetMode::Client);
		Provider.SetHasBaseEntityClass(true);
		Provider.AddNonActorClass(ComponentClassId);
		Provider.AddActor(230, ServerWorldId, ComponentClassId, TEXT("ServerEntityComponent"), nullptr);
		Provider.AddActor(231, ClientWorldId, ComponentClassId, TEXT("ClientEntityComponent"), nullptr);

		const uint64 IrisNetId = UE::ObjectTrace::MakeObjectNetId(UE::ObjectTrace::ENetIdSpace::IrisHandle, 5400);
		Provider.SetNetId(230, IrisNetId);
		Provider.SetNetId(231, IrisNetId);

		const TArray<uint64> Counterparts = RunMatcher(Provider, 231);
		TestEqual(TEXT("replicated component is skipped even when BaseEntity is traced"), Counterparts.Num(), 0);
	}

	// When /Script/Entity.BaseEntity was never traced, a non-actor entity class is not admitted through the AActor filter.
	{
		FFakeGameplayProvider Provider;
		Provider.AddWorld(ServerWorldId, FWorldInfo::ENetMode::DedicatedServer);
		Provider.AddWorld(ClientWorldId, FWorldInfo::ENetMode::Client);
		Provider.AddEntityClass(EntityClassId);
		Provider.SetHasBaseEntityClass(false);
		Provider.AddActor(240, ServerWorldId, EntityClassId, TEXT("ServerEntity"), nullptr);
		Provider.AddActor(241, ClientWorldId, EntityClassId, TEXT("ClientEntity"), nullptr);

		const uint64 IrisNetId = UE::ObjectTrace::MakeObjectNetId(UE::ObjectTrace::ENetIdSpace::IrisHandle, 5500);
		Provider.SetNetId(240, IrisNetId);
		Provider.SetNetId(241, IrisNetId);

		const TArray<uint64> Counterparts = RunMatcher(Provider, 241);
		TestEqual(TEXT("entity is skipped when BaseEntity class row is absent"), Counterparts.Num(), 0);
	}

	// When neither AActor nor /Script/Entity.BaseEntity was traced, the matcher early-outs cleanly with no counterparts.
	{
		FFakeGameplayProvider Provider;
		Provider.SetHasActorClass(false);
		Provider.SetHasBaseEntityClass(false);
		Provider.AddWorld(ServerWorldId, FWorldInfo::ENetMode::DedicatedServer);
		Provider.AddWorld(ClientWorldId, FWorldInfo::ENetMode::Client);
		Provider.AddActor(250, ServerWorldId, PawnClassId, TEXT("ServerPawn"), nullptr);
		Provider.AddActor(251, ClientWorldId, PawnClassId, TEXT("ClientPawn"), nullptr);

		const uint64 IrisNetId = UE::ObjectTrace::MakeObjectNetId(UE::ObjectTrace::ENetIdSpace::IrisHandle, 5600);
		Provider.SetNetId(250, IrisNetId);
		Provider.SetNetId(251, IrisNetId);

		const TArray<uint64> Counterparts = RunMatcher(Provider, 251);
		TestEqual(TEXT("recording with neither AActor nor BaseEntity traced yields no counterpart"), Counterparts.Num(), 0);
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
