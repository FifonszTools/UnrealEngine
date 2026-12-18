// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/AnsiString.h"
#include "Containers/ArrayView.h"
#include "Containers/Utf8String.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Templates/Function.h"
#include "VersePredictsContext.h"
#include "VerseString.h"
#include "VerseValue.h"
#include "VerseVM/VVMNativeFunction.h"
#include "VerseVM/VVMRuntimeError.h"

#if WITH_ENGINE
#include "UnrealEngine.h"
#else
#include "VersePredictsTesting.h"
#endif

#define PREDICTS_DIE(Format, ...) \
	do \
	{ \
		LowLevelFatalError(TEXT(Format), ##__VA_ARGS__); \
	} \
	while (false)
#define PREDICTS_DIE_UNLESS(Condition, Format, ...) \
	do \
	{ \
		if (UNLIKELY(!(Condition))) \
		{ \
			PREDICTS_DIE(Format, ##__VA_ARGS__); \
		} \
	} \
	while (false)

class FProperty;

struct FVersePredictsTimer
{
	FTimerHandle Handle;
	TWeakObjectPtr<class UWorld> World;
	FVersePredictsNode Node;
	bool IsValid() const
	{
#if WITH_ENGINE
		return Handle.IsValid() && World.IsValid();
#else
		return Handle.IsValid();
#endif
	}
	void Reset()
	{
		Handle = FTimerHandle{};
		World.Reset();
	}
	bool operator==(const FVersePredictsTimer&) const = default;
};
inline uint32 GetTypeHash(const FVersePredictsTimer& Timer)
{
	const auto& [A, B, C] = Timer;
	return HashCombine(GetTypeHash(A), GetTypeHash(B), GetTypeHash(C));
}

enum class EPredictsKind : uint8
{
	String		 = 0,
	Class		 = 1,
	ObjectHeader = 2,
	Object		 = 3,
	VObjectStub	 = 4,
	Function	 = 5,
	_Num
};

struct FVersePredictsID
{
	FVersePredictsID() = default;
	uint64 Value{0};

	//   [63:24] Generation (40 bits — bumped on seq reuse)
	//   [23:4]  Sequence   (20 bits — index into per-kind arrays, 0 = invalid)
	//   [3]     DeadBit    (1 bit — set when transmitting a tombstone)
	//   [2:0]   Kind       (3 bits — EPredictsKind)
	static constexpr int32 NumKinds = int32(EPredictsKind::_Num);

	static constexpr uint64 KindBits = 3;
	static constexpr uint64 KindMask = (uint64{1} << KindBits) - 1;
	static constexpr uint64 DeadBit  = uint64{1} << KindBits;
	static constexpr uint64 SeqShift = KindBits + 1;
	static constexpr uint64 SeqBits  = 20;
	static constexpr uint64 SeqMask  = (uint64{1} << SeqBits) - 1;
	static constexpr uint64 GenShift  = SeqShift + SeqBits;

	explicit FVersePredictsID(int64 InValue) : FVersePredictsID{uint64(InValue)} {}
	explicit FVersePredictsID(uint64 InValue) : Value{InValue} {}
	FVersePredictsID(EPredictsKind Kind, uint32 Seq, uint64 Gen)
		: Value{(Gen << GenShift) | (uint64{Seq} << SeqShift) | static_cast<uint64>(Kind)}
	{
	}

	EPredictsKind Kind() const { return static_cast<EPredictsKind>(Value & KindMask); }
	uint32 Seq() const { return static_cast<uint32>((Value >> SeqShift) & SeqMask); }
	uint64 Gen() const { return Value >> GenShift; }
	bool IsDead() const { return (Value & DeadBit) != 0; }
	FVersePredictsID AsDead() const { return FVersePredictsID{Value | DeadBit}; }
	FVersePredictsID ClearDead() const { return FVersePredictsID{Value & ~DeadBit}; }
	bool IsValid() const { return Seq() != 0; }
	bool operator==(const FVersePredictsID&) const = default;
};
static_assert(sizeof(FVersePredictsID) == sizeof(int64));
inline uint32 GetTypeHash(const FVersePredictsID ID)
{
	return GetTypeHash(ID.Value);
}

inline FVersePredictsID ObjectCellIDFrom(FVersePredictsID HeaderCellID)
{
	PREDICTS_DIE_UNLESS(HeaderCellID.Kind() == EPredictsKind::ObjectHeader,
		"expected ObjectHeader, got %u", static_cast<uint32>(HeaderCellID.Kind()));
	return FVersePredictsID{EPredictsKind::Object, HeaderCellID.Seq(), HeaderCellID.Gen()};
}

inline FVersePredictsID HeaderCellIDFrom(FVersePredictsID ObjectCellID)
{
	PREDICTS_DIE_UNLESS(ObjectCellID.Kind() == EPredictsKind::Object,
		"expected Object, got %u", static_cast<uint32>(ObjectCellID.Kind()));
	return FVersePredictsID{EPredictsKind::ObjectHeader, ObjectCellID.Seq(), ObjectCellID.Gen()};
}

struct FVersePredictsManagedObjectHandler;

union FPredictsCell
{
	struct FObjectHeader
	{
		uint32 ManagedContext{0};
		FVersePredictsID ClassCellID;
		TArray<uint8>* ManagedID{nullptr};
	};

	struct FObject
	{
		TWeakObjectPtr<UObject> Obj;
		const FVersePredictsManagedObjectHandler* ManagedHandler{nullptr};
	};

	struct FFunc
	{
		FVersePredictsID Context;
		FVersePredictsID SelfID;
		FVersePredictsID FuncNameStringID;
	};

	struct FClass
	{
		TWeakObjectPtr<UClass> Ptr;
		FVersePredictsID PathStringID;
	};

	FPredictsCell() : String{nullptr} {}
	explicit FPredictsCell(FObjectHeader InObjectHeader) : ObjectHeader{InObjectHeader} {}
	explicit FPredictsCell(FObject InObject) : Object{InObject} {}
	explicit FPredictsCell(FFunc InFunc) : Func{InFunc} {}
	explicit FPredictsCell(FAnsiString* InString) : String{InString} {}
	explicit FPredictsCell(FClass InClass) : Class{InClass} {}
	~FPredictsCell() = default;
	FPredictsCell(const FPredictsCell&) = default;
	FPredictsCell(FPredictsCell&&) = default;
	FPredictsCell& operator=(const FPredictsCell&) = default;
	FPredictsCell& operator=(FPredictsCell&&) = default;

	static void CheckCompiletimeInvariants()
	{
		static_assert(std::is_trivially_copyable_v<FPredictsCell>);
		static_assert(std::is_trivially_destructible_v<FPredictsCell>);
		static_assert(sizeof(FObject) <= sizeof(FObjectHeader));
	}

	FObjectHeader		ObjectHeader;
	FObject				Object;
	FFunc				Func;
	FAnsiString*		String;
	FClass				Class;
};

using FVersePredictsVarKeys = TMap<FVersePredictsID, TSet<FAnsiString>>;

struct FVersePredictsManagedObjectServer
{
	UObject* const WorldContext{nullptr};
	UNetConnection* const Connection{nullptr};
	FVersePredictsNode ClientNode;

	FMemoryWriter ManagedID;
};

struct FVersePredictsManagedObjectClient
{
	UObject* const WorldContext{nullptr};
	UNetConnection* const Connection{nullptr};
	FVersePredictsNode Node;

	FMemoryReader ManagedID;
};

struct FIrisRelevancyInfo
{
	enum class EStatus : uint8
	{
		AlwaysRelevant,   // Relevant for all clients, no tracking
		NeverRelevant,    // Never relevant for any client
		Pending,          // Unknown for now, re-query next pass
		Tracked,          // Iris-backed, participates in relevancy tracking
	};
	EStatus Status;

	// Optional Iris relevancy source for a Tracked managed object (must be null for other statuses).
	// Once associated with a source, subsequent queries must return the same source.
	UObject* RelevancySource{nullptr};
};

struct FVersePredictsManagedObjectHandler
{
	// This struct provides an interop layer between <predicts> and existing native frameworks that
	// manage their own UObject replication.
	//
	// On the server:
	//
	//	 Implement `ServerClaimObject` to take ownership of a UObject, and optionally
	//	 `ServerGetObjectID` to serialize a network-representation of your object ID to be consumed
	//	 by `ClientSetObjectID` or `ClientFindObjectWithID` as appropriate.
	//
	// On the client:
	//	 Frameworks can interop with <predicts> replication in one of two ways:
	//		 a) Fully control UObject lookup/creation by implementing `ClientFindObjectWithID`
	//			(return `nullptr` if the object isn’t found or invalid), or
	//		 b) Let <predicts> create the UObject for you; implement `ClientSetObjectID` to link the
	//			replicated data in `FVersePredictsManagedObjectClient::ManagedID` to your object's
	//			clientside state.
	//
	// Frameworks can optionally define `ClientIsObjectValid` to handle cases where objects might
	// become invalid for framework-specific reasons. This check is only supported for handlers that
	// implement `ClientFindObjectWithID`. Checks that need only the object can instead define
	// `ClientIsObjectValidWithoutID`, avoiding construction of the managed-ID reader on each check.
	// Define at most one of the two validity callbacks.
	//
	// `ClientFindObjectWithID` returns a different object for each server object that exists at the same
	// time. An object it returned for one server object may be returned for another only after the server
	// has ended the first.
	//
	// Register handlers via `IVersePredictsModule::WithManagedObjectHandler`.

	TFunction<bool(UObject*)> ServerClaimObject;
	TFunction<void(UObject*, FVersePredictsManagedObjectServer&)> ServerGetObjectID;
	TFunction<FIrisRelevancyInfo(UObject*)> ServerGetIrisRelevancyInfo;
	TFunction<void(UObject*, FVersePredictsManagedObjectClient&)> ClientSetObjectID;
	TFunction<UObject*(FVersePredictsManagedObjectClient&)> ClientFindObjectWithID;
	TFunction<bool(const UObject*, FVersePredictsManagedObjectClient&)> ClientIsObjectValid;
	TFunction<bool(const UObject*)> ClientIsObjectValidWithoutID;

	bool IsValid() const
	{
		if (!ServerClaimObject)
		{
			return false;
		}
		// At least one of the client-side resolvers must be set. Both may be set together:
		// `ClientFindObjectWithID` returns the framework-owned UObject at load time, and
		// `ClientSetObjectID` fires as a post-replication thunk once Predicts has bound an ID to
		// that UObject on the client.
		if (!ClientFindObjectWithID && !ClientSetObjectID)
		{
			return false;
		}
		// Validity callbacks only make sense for framework-owned objects (FindObjectWithID).
		if ((ClientIsObjectValid || ClientIsObjectValidWithoutID) && !ClientFindObjectWithID)
		{
			return false;
		}
		if (ClientIsObjectValid && ClientIsObjectValidWithoutID)
		{
			return false;
		}

		return true;
	}

	FString Name;
};

/// Delivered to consumers of `ClientAddPredictsFuncRegistrationListener` when a new
/// `<predicts>` function cell arrives on the client for a subscribed context object.
struct FPredictsFuncRegistration
{
	FVersePredictsID FuncCellID;
	UObject* SelfObject;
};

DECLARE_DELEGATE_OneParam(FClientOnPredictsFuncRegistered, const FPredictsFuncRegistration&);

struct FVersePredictsClientRuntimeError
{
	FVersePredictsNode ClientNode;
	TWeakObjectPtr<class UWorld> World;
	Verse::ERuntimeDiagnostic Diagnostic{};
	FUtf8String Message;
	FUtf8String Callstack;
};

DECLARE_MULTICAST_DELEGATE_OneParam(FServerOnPredictsClientRuntimeErrorReport, const FVersePredictsClientRuntimeError&);

/** A received <predicts> field about to be written on a client; a listener that applies it itself sets bClaimed and the stock write skips it. */
struct FPredictsReceivedField
{
	const FProperty* Property{nullptr};
	const void* Value{nullptr};
	bool bClaimed{false};
};

/** Client: one object's received fields before they are written; ServerFrame is the server simulation frame the values start at (0 without a world tick driver); Value is only valid during the broadcast. */
DECLARE_MULTICAST_DELEGATE_FourParams(FClientOnPredictsFieldsReceived, const UObject* /*WorldContext*/, UObject& /*Object*/, TArrayView<FPredictsReceivedField> /*Fields*/, uint64 /*ServerFrame*/);

/**
 * Client: a payload from the server was taken in: any payload on the RPC, an empty one on the data streams.
 * On the data streams the frame of a payload with fields comes with them, through FClientOnPredictsFieldsReceived.
 * ServerFrame is the server simulation frame the server had reached when it sent it, never 0.
 * A field the payload had no room for, or one sent again after a loss, can still follow.
 */
DECLARE_MULTICAST_DELEGATE_TwoParams(FClientOnPredictsPayloadReceived, const UObject* /*WorldContext*/, uint64 /*ServerFrame*/);

/** Server <predicts> runtime counters, plain increments on the registration and replication paths; reset each time the "VersePredicts.ServerStats" net analytics event is sent. The loaded declaration counts are computed when the stats are read, never stored. */
struct FVersePredictsServerStats
{
	/** Function cells created by `<predicts>` subscriptions, and objects first registered. */
	uint64 NumFuncCellsRegistered = 0;
	uint64 NumObjectsRegistered = 0;
	/** Times a `<predicts>` field was marked dirty for replication. */
	uint64 NumFieldDirtyMarks = 0;
	/** Per-client payloads that carried state, relevancy changes or dead objects, and the bytes handed to the transport: the client RPC's packets (compressed payload and OOB chunks with their framing), or over data streams the definitions payloads plus the field sections of packets sent. The client's BytesReceived counts the same bytes. */
	uint64 NumPayloads = 0;
	uint64 BytesSent = 0;
	uint64 NumClientErrorReports = 0;
	int32 PeakClients = 0;
	/** Cut-offs per client node, excluding split-screen cut-offs and nodes that join already cut off. */
	uint64 NumClientsCutOff = 0;
	uint64 NumNetworkTrips = 0;
	/** Connections cut off because the definitions stream couldn't take a player's initial sync. */
	uint64 NumInitialSyncOverflows = 0;
	/** Connection closures requested by <predicts> on the server. */
	uint64 NumConnectionsClosed = 0;
	/** `<predicts>` functions and vars declared by the still-loaded UVerseClasses of every object the server registered, inherited ones included, a shared base and a var <override> counted once. */
	uint32 NumPredictsFunctionsLoaded = 0;
	uint32 NumPredictsVarsLoaded = 0;
};

/** Why <predicts> closed the network connection on the client or server. */
enum class EPredictsConnectionCloseReason : uint8
{
	/** The server couldn't queue a definitions payload and couldn't disable <predicts> alone. */
	DefinitionsBacklog,
	/** The definitions data stream failed. */
	DefinitionsStreamError,
	/** The client sent data on the server-only field stream. */
	UnexpectedClientData,
	/** The client couldn't read the definitions payload header. */
	MalformedDefinitions,
	/** The client couldn't decompress field records on the definitions stream. */
	MalformedFields,
};

/** Returns the close reason's name or "Unknown" for an unrecognized value. */
inline const TCHAR* LexToString(EPredictsConnectionCloseReason Reason)
{
	switch (Reason)
	{
	case EPredictsConnectionCloseReason::DefinitionsBacklog:
		return TEXT("DefinitionsBacklog");
	case EPredictsConnectionCloseReason::DefinitionsStreamError:
		return TEXT("DefinitionsStreamError");
	case EPredictsConnectionCloseReason::UnexpectedClientData:
		return TEXT("UnexpectedClientData");
	case EPredictsConnectionCloseReason::MalformedDefinitions:
		return TEXT("MalformedDefinitions");
	case EPredictsConnectionCloseReason::MalformedFields:
		return TEXT("MalformedFields");
	}
	return TEXT("Unknown");
}

/** Client <predicts> runtime counters for one client node (IVersePredictsModule::ConsumeLocalClientStats). */
struct FVersePredictsClientStats
{
	/** `<predicts>` functions run on this client, resim replays included. */
	uint64 NumInvokes = 0;
	/** `<predicts>` calls aborted by an InfiniteLoop or AbortExecution script exception (the ones the circuit breaker sees); a trip is the abort that stops further calls until the breaker is reset. */
	uint64 NumAborts = 0;
	/** Total circuit breaker trips. Each server-initiated trip counts once per connection. */
	uint64 NumCircuitBreakerTrips = 0;
	uint64 NumExecutionFailureTrips = 0;
	uint64 NumDataStreamDesyncTrips = 0;
	uint64 NumConnectionOverloadTrips = 0;
	uint64 NumInitialSyncOverflowTrips = 0;
	/** Cut-offs for split-screen play count once per connection and are excluded from the trip total. */
	uint64 NumSplitScreenCutOffs = 0;
	uint64 BytesReceived = 0;
	/** Field records received over the data streams that carry every field of their object, and ones the server sent again after their packet was lost. */
	uint64 NumFullFieldRecordsReceived = 0;
	uint64 NumResentFieldRecordsReceived = 0;

	bool operator==(const FVersePredictsClientStats&) const = default;

	bool HasAnyData() const
	{
		return *this != FVersePredictsClientStats{};
	}

	void Accumulate(const FVersePredictsClientStats& Other)
	{
		NumInvokes += Other.NumInvokes;
		NumAborts += Other.NumAborts;
		NumCircuitBreakerTrips += Other.NumCircuitBreakerTrips;
		NumExecutionFailureTrips += Other.NumExecutionFailureTrips;
		NumDataStreamDesyncTrips += Other.NumDataStreamDesyncTrips;
		NumConnectionOverloadTrips += Other.NumConnectionOverloadTrips;
		NumInitialSyncOverflowTrips += Other.NumInitialSyncOverflowTrips;
		NumSplitScreenCutOffs += Other.NumSplitScreenCutOffs;
		BytesReceived += Other.BytesReceived;
		NumFullFieldRecordsReceived += Other.NumFullFieldRecordsReceived;
		NumResentFieldRecordsReceived += Other.NumResentFieldRecordsReceived;
	}
};

#if !WITH_ENGINE || (WITH_EDITOR && WITH_AUTOMATION_WORKER)
class FScopedPredictsDebugFrame
{
public:
	VERSEPREDICTS_API FScopedPredictsDebugFrame();

	FScopedPredictsDebugFrame(const FScopedPredictsDebugFrame&) = delete;
	FScopedPredictsDebugFrame(FScopedPredictsDebugFrame&&) = delete;
	FScopedPredictsDebugFrame& operator=(const FScopedPredictsDebugFrame&) = delete;
	FScopedPredictsDebugFrame& operator=(FScopedPredictsDebugFrame&&) = delete;
};
#endif
