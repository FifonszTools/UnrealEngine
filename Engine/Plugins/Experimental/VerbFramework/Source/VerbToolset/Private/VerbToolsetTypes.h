// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "StructUtils/InstancedStruct.h"
#include "UObject/ObjectMacros.h"

#include "VerbToolsetTypes.generated.h"

/**
 * The world a result was read from. A PIE session with clients has a server world and client worlds in one process; they
 * can share WorldName, so tell them apart by WorldPath (or PIEInstanceId and NetMode).
 */
USTRUCT()
struct FVerbToolsetWorldInfo
{
	GENERATED_BODY()

	/** Full object path of the world, for example /Temp/UEDPIE_0_Untitled_0.Untitled. Pass it as {"refPath": WorldPath} to select this world. Empty when no world was used. */
	UPROPERTY()
	FString WorldPath;

	/** World name; not unique (a PIE server and its clients can share it). Empty when no world was used. */
	UPROPERTY()
	FString WorldName;

	/** PIE instance id of the world's package (0 for the first PIE world, 1 for the next, ...); -1 when not a PIE world. */
	UPROPERTY()
	int32 PIEInstanceId = -1;

	/** World type: PIE, Game, Editor, EditorPreview, GamePreview, GameRPC, Inactive or None. */
	UPROPERTY()
	FString WorldType;

	/** Net mode: Standalone, DedicatedServer, ListenServer or Client. */
	UPROPERTY()
	FString NetMode;
};

/** One recorded verb broadcast. */
USTRUCT()
struct FVerbTraceEntry
{
	GENERATED_BODY()

	/** Process-wide broadcast id, increasing from 1. Pass it to ExplainVerbDelivery. */
	UPROPERTY()
	int64 SequenceId = 0;

	/** Path of the broadcast message struct, for example /Script/Verb.VerbMessageBase. */
	UPROPERTY()
	FString MessageType;

	/** Path of the message native listeners receive after resolution; empty when bNativeDispatch is false. */
	UPROPERTY()
	FString ResolvedMessageType;

	/** Name of the author after IVerbParticipant redirection. */
	UPROPERTY()
	FString AuthorName;

	/** Class name of the author after IVerbParticipant redirection. */
	UPROPERTY()
	FString AuthorClass;

	/** World time of the broadcast, in seconds. */
	UPROPERTY()
	double WorldTimeSeconds = 0.0;

	/** Engine frame counter at the broadcast. */
	UPROPERTY()
	int64 FrameNumber = 0;

	/** Listeners held by the author's participant bucket when the broadcast started. */
	UPROPERTY()
	int32 NumInBucketAtBroadcast = 0;

	/** Listeners that accepted the message; -1 while the broadcast is still dispatching. */
	UPROPERTY()
	int32 NumDelivered = -1;

	/** True if native listeners can receive the message. Always false for a message with a resolver (see bHasResolver). */
	UPROPERTY()
	bool bNativeDispatch = false;

	/**
	 * True if the message has a resolver that turns it into another message at dispatch. The recorder never
	 * runs a resolver, so for such a message ResolvedMessageType is empty and its native listeners cannot be explained.
	 */
	UPROPERTY()
	bool bHasResolver = false;

	/** True if the message supports event object listeners (a bridge module). */
	UPROPERTY()
	bool bEventObjectDispatch = false;

	/** Copy of the message as broadcast. Fields the message keeps outside reflection are not included. */
	UPROPERTY()
	FInstancedStruct Message;

	/** The message's own ToString(), captured at broadcast; empty if the message does not implement it. */
	UPROPERTY()
	FString MessageText;
};

/** Result of GetRecentVerbs. */
USTRUCT()
struct FVerbTraceResult
{
	GENERATED_BODY()

	/** World the entries were recorded in. */
	UPROPERTY()
	FVerbToolsetWorldInfo WorldInfo;

	/** Recorded broadcasts, newest first. */
	UPROPERTY()
	TArray<FVerbTraceEntry> Entries;

	/** Broadcasts recorded in this world since it started, including entries the ring buffer has evicted. */
	UPROPERTY()
	int32 TotalRecorded = 0;

	/** True if more broadcasts were recorded than Entries holds (evicted, filtered by MaxEntries, or both). */
	UPROPERTY()
	bool bTruncated = false;

	/** Why the result is empty or partial, when it is. */
	UPROPERTY()
	FString Note;
};

/** One reflected field of a verb message or filter struct. */
USTRUCT()
struct FVerbFieldInfo
{
	GENERATED_BODY()

	/** Property name; the JSON key is the same name. */
	UPROPERTY()
	FString Name;

	/** C++ type of the property. */
	UPROPERTY()
	FString CppType;

	/** Property tooltip, when the build keeps metadata. */
	UPROPERTY()
	FString Doc;

	/** True if a parent struct declares the field. */
	UPROPERTY()
	bool bInherited = false;
};

/** One verb message or verb filter struct. */
USTRUCT()
struct FVerbTypeInfo
{
	GENERATED_BODY()

	/** Struct name without prefix, for example VerbMessageBase. */
	UPROPERTY()
	FString Name;

	/** Struct path, used as "_structType" when a tool takes the struct as input. */
	UPROPERTY()
	FString Path;

	/** Path of the parent struct; empty for a root. */
	UPROPERTY()
	FString Parent;

	/** "Message" for FVerbMessageBase children, "Filter" for FVerbFilter children. */
	UPROPERTY()
	FString Kind;

	/** Struct tooltip, when the build keeps metadata. */
	UPROPERTY()
	FString Doc;

	/** Reflected fields, own and inherited; empty when bIncludeFields is false. */
	UPROPERTY()
	TArray<FVerbFieldInfo> Fields;
};

/** Result of DescribeVerbVocabulary. */
USTRUCT()
struct FVerbVocabularyResult
{
	GENERATED_BODY()

	/** Matching message and filter structs, sorted by Kind then Name. */
	UPROPERTY()
	TArray<FVerbTypeInfo> Types;

	/** Structs that matched the filter, before MaxTypes was applied. */
	UPROPERTY()
	int32 TotalMatched = 0;

	/** True if TotalMatched is larger than Types. */
	UPROPERTY()
	bool bTruncated = false;

	/** Test-only structs that matched NameFilter but were left out (bIncludeTestTypes false); not counted in TotalMatched. */
	UPROPERTY()
	int32 NumTestTypesExcluded = 0;
};

/** One registered verb listener. */
USTRUCT()
struct FVerbListenerInfo
{
	GENERATED_BODY()

	/** Name of the listener handle object. */
	UPROPERTY()
	FString HandleName;

	/** Listener struct name, for example NativeVerbFilterListener_Shared or a bridge module listener. */
	UPROPERTY()
	FString ListenerKind;

	/** Path of the message type a type listener matches; empty for other listeners. */
	UPROPERTY()
	FString MessageType;

	/** Path of the filter struct a native filter listener evaluates; empty for other listeners. */
	UPROPERTY()
	FString FilterType;

	/** Copy of the filter a native filter listener evaluates; empty for other listeners. */
	UPROPERTY()
	FInstancedStruct FilterValue;

	/** The listener's own description. */
	UPROPERTY()
	FString Description;

	/** Path names of the listener's participants, at most MaxParticipantsPerListener. */
	UPROPERTY()
	TArray<FString> Participants;

	/** Number of participants, including those not listed. */
	UPROPERTY()
	int32 NumParticipants = 0;

	/** True if Participants lists fewer than NumParticipants. */
	UPROPERTY()
	bool bParticipantsTruncated = false;
};

/** Result of ListVerbListeners. */
USTRUCT()
struct FVerbListenerListResult
{
	GENERATED_BODY()

	/** World the listeners are registered in. */
	UPROPERTY()
	FVerbToolsetWorldInfo WorldInfo;

	/** Matching listeners, sorted by handle name. */
	UPROPERTY()
	TArray<FVerbListenerInfo> Listeners;

	/** Matching listeners before MaxListeners was applied. */
	UPROPERTY()
	int32 TotalListeners = 0;

	/** True if TotalListeners is larger than Listeners. */
	UPROPERTY()
	bool bTruncated = false;

	/** Why the result is empty, when it is. */
	UPROPERTY()
	FString Note;
};

/** Result of one check in the delivery mirror. */
UENUM()
enum class EVerbCheck : uint8
{
	/** The check passed. */
	Pass,
	/** The check failed. */
	Fail,
	/** The check does not apply to this listener. */
	NotApplicable,
	/** The check could not be run. */
	NotEvaluated
};

/** Why a listener did or did not receive a broadcast. */
UENUM()
enum class EVerbDeliveryVerdict : uint8
{
	/** The listener accepted the message. */
	Delivered,
	/** The listener was invalid or unregistered. */
	ListenerInvalid,
	/** The message cannot reach native listeners. */
	NoNativeDispatch,
	/** The author is not among the listener's participants. */
	AuthorNotParticipant,
	/** The message is not the listened type or a child of it. */
	TypeMismatch,
	/** The listener's filter rejected the message. */
	FilterRejected,
	/** The tool cannot reproduce this listener's decision (bridge listener, or the filter could not be run). */
	NotReproducible
};

/** When a listener was in the author's bucket. */
UENUM()
enum class EVerbListenerPresence : uint8
{
	AtBroadcastAndNow,
	AtBroadcastOnly,
	NowOnly
};

/** Kind of stale or suspicious listener state. */
UENUM()
enum class EVerbStaleKind : uint8
{
	/** The listener's handle object is gone; the validation ticker removes it. */
	HandleDead,
	/** The listener fails IsValid(); the validation ticker removes it. */
	ListenerInvalid,
	/** A participant slot is null; nothing removes it. */
	ParticipantNull,
	/** A participant is garbage (destroyed); nothing removes it. */
	ParticipantGarbage,
	/** A participant belongs to another world; nothing removes it. */
	ParticipantOtherWorld,
	/** The listener has no participant, so it cannot fire. May be waiting for one. */
	NoParticipants,
	/** A participant bucket whose key object is gone. */
	BucketKeyDead,
	/** An empty, unlocked participant bucket. */
	BucketEmpty,
	/** A bucket holds a listener whose handle is not registered. */
	BucketOrphanListener,
	/** A live participant's bucket lacks the listener (index drift). */
	BucketMissingListener
};

/** One listener's delivery decision for a recorded broadcast. */
USTRUCT()
struct FVerbListenerDeliveryInfo
{
	GENERATED_BODY()

	/** Name of the listener handle object; empty when the handle is gone. */
	UPROPERTY()
	FString HandleName;

	/** Listener struct name. */
	UPROPERTY()
	FString ListenerKind;

	/** Path of the message type a type listener matches. */
	UPROPERTY()
	FString MessageType;

	/** Path of the filter struct a filter listener evaluates. */
	UPROPERTY()
	FString FilterType;

	/** When the listener was in the author's bucket. */
	UPROPERTY()
	EVerbListenerPresence Presence = EVerbListenerPresence::AtBroadcastAndNow;

	/** False if the listener was invalid or unregistered. */
	UPROPERTY()
	bool bListenerValid = false;

	/** Whether the exact author is among the participants. */
	UPROPERTY()
	EVerbCheck AuthorIsParticipant = EVerbCheck::NotApplicable;

	/** Whether the message is the listened type (type listeners). */
	UPROPERTY()
	EVerbCheck TypeMatch = EVerbCheck::NotApplicable;

	/** Whether the filter passed (filter listeners). */
	UPROPERTY()
	EVerbCheck FilterPass = EVerbCheck::NotApplicable;

	/** The filter's delta when it passed. */
	UPROPERTY()
	double FilterDelta = 0.0;

	/** The decision. */
	UPROPERTY()
	EVerbDeliveryVerdict Verdict = EVerbDeliveryVerdict::NotReproducible;

	/** The decision in words. */
	UPROPERTY()
	FString Reason;
};

/** Result of ExplainVerbDelivery. */
USTRUCT()
struct FVerbDeliveryExplanation
{
	GENERATED_BODY()

	/** World the broadcast happened in. */
	UPROPERTY()
	FVerbToolsetWorldInfo WorldInfo;

	/** The broadcast explained. */
	UPROPERTY()
	int64 SequenceId = 0;

	/** Path of the broadcast message struct. */
	UPROPERTY()
	FString MessageType;

	/** Path of the message native listeners received; empty when none could. */
	UPROPERTY()
	FString ResolvedMessageType;

	/** Author after IVerbParticipant redirection. */
	UPROPERTY()
	FString AuthorName;

	/** False if the author object is gone. */
	UPROPERTY()
	bool bAuthorAlive = false;

	/** Object the author's participant key standardizes to (its bucket); empty if gone. */
	UPROPERTY()
	FString ParticipantKeyObject;

	/** True if native listeners could receive the message. */
	UPROPERTY()
	bool bNativeDispatch = false;

	/** True if the message supports event object listeners (a bridge module). */
	UPROPERTY()
	bool bEventObjectDispatch = false;

	/** "Snapshot": verdicts recorded at broadcast (VerbToolset.ExplainAtBroadcast was 1). "Reconstructed": evaluated now. */
	UPROPERTY()
	FString Source;

	/** True if a garbage collection started since the broadcast. */
	UPROPERTY()
	bool bGarbageCollectedSinceCapture = false;

	/** Listeners that accepted the message, as the dispatch counted them. */
	UPROPERTY()
	int32 RecordedNumDelivered = -1;

	/** Listeners this explanation marks Delivered among those in the bucket at broadcast. */
	UPROPERTY()
	int32 PredictedNumDelivered = 0;

	/** True if no listener was registered for the author's participant key, at the broadcast or now; Listeners is then empty and a Note says so. */
	UPROPERTY()
	bool bNoListenerForAuthorKey = false;

	/** One entry per listener in the bucket at broadcast or now. */
	UPROPERTY()
	TArray<FVerbListenerDeliveryInfo> Listeners;

	/** True if MaxListeners cut the list. */
	UPROPERTY()
	bool bTruncated = false;

	/** What could not be recovered or does not match. */
	UPROPERTY()
	TArray<FString> Notes;
};

/** One non-default field and whether resetting it flips the filter verdict. */
USTRUCT()
struct FVerbFieldInfluence
{
	GENERATED_BODY()

	/** "Filter" or "Message". */
	UPROPERTY()
	FString Owner;

	/** Property name. */
	UPROPERTY()
	FString Field;

	/** The value given. */
	UPROPERTY()
	FString ValueText;

	/** The type default the field was reset to. */
	UPROPERTY()
	FString DefaultText;

	/** True if resetting this field alone flips the verdict. */
	UPROPERTY()
	bool bFlipsVerdict = false;
};

/** Result of DryRunVerbFilter. */
USTRUCT()
struct FVerbFilterDryRunResult
{
	GENERATED_BODY()

	/** False when the message never reaches native filters (SupportNativeListeners false). */
	UPROPERTY()
	bool bReachesNativeFilters = false;

	/** The filter struct's own Evaluate result. Not proof of a match when bMatchesBaseFilterDefault is true. */
	UPROPERTY()
	bool bPassed = false;

	/** The filter's GetDelta, when it passed. */
	UPROPERTY()
	double Delta = 0.0;

	/**
	 * True when this result cannot be told apart from FVerbFilter's default behaviour (Evaluate always true, GetDelta 1.0):
	 * the filter passed the message with delta 1.0 and also passed an empty FVerbMessageBase probe with delta 1.0. The filter
	 * type then probably does not implement Evaluate itself, and its real matching (if any) runs in some other system, so
	 * bPassed says nothing about whether the filter matches the message.
	 */
	UPROPERTY()
	bool bMatchesBaseFilterDefault = false;

	/** Path of the filter struct. */
	UPROPERTY()
	FString FilterType;

	/** Path of the message struct given. */
	UPROPERTY()
	FString MessageType;

	/** Path of the message the filter evaluated, after resolution. */
	UPROPERTY()
	FString ResolvedMessageType;

	/**
	 * Non-default top-level fields of the filter and the resolved message, each reset alone to its default and the filter
	 * re-run (counterfactual). Shows single fields whose reset flips the verdict; it does not find causes that need two fields
	 * changed together, and it does not test fields already at their default.
	 */
	UPROPERTY()
	TArray<FVerbFieldInfluence> DecisiveFields;

	/** Caveats. */
	UPROPERTY()
	FString Note;
};

/** Result of SendTestVerb. */
USTRUCT()
struct FVerbSendResult
{
	GENERATED_BODY()

	/** World the message was broadcast in. */
	UPROPERTY()
	FVerbToolsetWorldInfo WorldInfo;

	/** Trace id of this broadcast; -1 if the recorder did not record it. */
	UPROPERTY()
	int64 SequenceId = -1;

	/** Author after IVerbParticipant redirection. */
	UPROPERTY()
	FString ResolvedAuthor;

	/** Listeners in the author's bucket before the broadcast. */
	UPROPERTY()
	int32 NumListenersInBucket = 0;

	/** Listeners that accepted the message. */
	UPROPERTY()
	int32 NumDelivered = 0;

	/** Caveats. */
	UPROPERTY()
	FString Note;
};

/** A listener found through a participant. */
USTRUCT()
struct FVerbParticipantListenerRef
{
	GENERATED_BODY()

	UPROPERTY()
	FString HandleName;

	UPROPERTY()
	FString ListenerKind;

	UPROPERTY()
	FString MessageType;

	UPROPERTY()
	FString FilterType;

	/** The participant the listener holds that maps to this bucket. */
	UPROPERTY()
	FString HeldParticipant;
};

/** Result of ResolveVerbParticipant. */
USTRUCT()
struct FVerbParticipantResolution
{
	GENERATED_BODY()

	/** World of the object; empty when it has none. */
	UPROPERTY()
	FVerbToolsetWorldInfo WorldInfo;

	UPROPERTY()
	FString ObjectPath;

	UPROPERTY()
	FString ObjectClass;

	/** True if the object implements IVerbParticipant. */
	UPROPERTY()
	bool bImplementsVerbParticipant = false;

	/** What IVerbParticipant::GetVerbParticipant returns; empty if not implemented or null. */
	UPROPERTY()
	FString RedirectTarget;

	/** The author a broadcast from this object carries. */
	UPROPERTY()
	FString AsAuthor;

	/** The participant AddParticipant stores for this object. */
	UPROPERTY()
	FString AsParticipant;

	/** Object the participant key (bucket) standardizes to. */
	UPROPERTY()
	FString ParticipantKey;

	/** How the key was formed: Redirect, PlayerState, PlayerState via Controller, PlayerState via Pawn, PlayerState via Outer, or Self. */
	UPROPERTY()
	FString KeyRule;

	UPROPERTY()
	FString PlayerState;

	UPROPERTY()
	FString Controller;

	/** Listeners that hold AsAuthor exactly: native listeners hear this object's broadcasts. */
	UPROPERTY()
	TArray<FVerbParticipantListenerRef> ExactListeners;

	/** Listeners in the same bucket that do not hold AsAuthor: native listeners ignore this object; bridge listeners may hear it. */
	UPROPERTY()
	TArray<FVerbParticipantListenerRef> BucketOnlyListeners;

	UPROPERTY()
	bool bTruncated = false;

	UPROPERTY()
	TArray<FString> Notes;
};

/** One stale or suspicious finding. */
USTRUCT()
struct FVerbStaleFinding
{
	GENERATED_BODY()

	UPROPERTY()
	EVerbStaleKind Kind = EVerbStaleKind::HandleDead;

	/** Handle name; empty for bucket findings without a live handle. */
	UPROPERTY()
	FString HandleName;

	UPROPERTY()
	FString ListenerKind;

	/** What was found, in words. */
	UPROPERTY()
	FString Detail;

	/** True if the subsystem's validation ticker removes this on its next run. */
	UPROPERTY()
	bool bTickerWillClean = false;

	/** Objects that reference the live handle (bFindHandleReferencers). */
	UPROPERTY()
	TArray<FString> HandleReferencers;
};

/** Result of FindStaleVerbListeners. */
USTRUCT()
struct FVerbStaleListenerResult
{
	GENERATED_BODY()

	UPROPERTY()
	FVerbToolsetWorldInfo WorldInfo;

	/** Registered listeners. */
	UPROPERTY()
	int32 NumListeners = 0;

	/** Participant buckets. */
	UPROPERTY()
	int32 NumBuckets = 0;

	/** VerbFramework.ValidationFrequency, the validation ticker interval. */
	UPROPERTY()
	float ValidationIntervalSeconds = 0.f;

	UPROPERTY()
	TArray<FVerbStaleFinding> Findings;

	UPROPERTY()
	bool bTruncated = false;

	/** What this tool cannot decide from outside. */
	UPROPERTY()
	TArray<FString> CannotDecide;

	/** Why the result is empty, when it is. */
	UPROPERTY()
	FString Note;
};

/** Broadcast counters for one message type. */
USTRUCT()
struct FVerbTypeStats
{
	GENERATED_BODY()

	UPROPERTY()
	FString MessageType;

	UPROPERTY()
	int64 Count = 0;

	/** Listener deliveries summed over the broadcasts. */
	UPROPERTY()
	int64 NumDelivered = 0;

	/** Broadcasts whose author had no listener bucket. */
	UPROPERTY()
	int64 NumWithNoBucket = 0;

	UPROPERTY()
	double FirstWorldTime = 0.0;

	UPROPERTY()
	double LastWorldTime = 0.0;

	/** Count divided by the world seconds since first seen; 0 when no time has passed. */
	UPROPERTY()
	double RatePerSecond = 0.0;
};

/** Broadcast counters for one author. */
USTRUCT()
struct FVerbAuthorStats
{
	GENERATED_BODY()

	UPROPERTY()
	FString AuthorName;

	UPROPERTY()
	FString AuthorClass;

	UPROPERTY()
	bool bAlive = false;

	UPROPERTY()
	int64 Count = 0;

	/** The message type this author broadcast most. */
	UPROPERTY()
	FString TopMessageType;
};

/** Result of GetVerbBroadcastStats. */
USTRUCT()
struct FVerbBroadcastStatsResult
{
	GENERATED_BODY()

	UPROPERTY()
	FVerbToolsetWorldInfo WorldInfo;

	/** World time of the first counted broadcast. */
	UPROPERTY()
	double StatsStartWorldTime = 0.0;

	UPROPERTY()
	double NowWorldTime = 0.0;

	UPROPERTY()
	int64 TotalBroadcasts = 0;

	/** Newest trace id at the snapshot; diff two snapshots with it and TotalBroadcasts. */
	UPROPERTY()
	int64 SequenceIdAtSnapshot = 0;

	/** Per message type, by count descending. */
	UPROPERTY()
	TArray<FVerbTypeStats> Types;

	/** Top authors by count. */
	UPROPERTY()
	TArray<FVerbAuthorStats> Authors;

	UPROPERTY()
	bool bTypesTruncated = false;

	UPROPERTY()
	bool bAuthorsTruncated = false;

	/** True if a per-world cap (1024 types, 4096 authors) was hit; the excess is counted under "(other)". */
	UPROPERTY()
	bool bOverflowed = false;

	UPROPERTY()
	FString Note;
};
