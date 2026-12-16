// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "ToolsetCore/ToolsetProvider.h"
#include "UObject/Object.h"
#include "VerbToolsetTypes.h"

#include "VerbToolset.generated.h"

class UWorld;

/**
 * Inspects the Verb gameplay-event framework in this editor process: recent verb broadcasts, the message and filter
 * vocabulary, and registered listeners. World-scoped tools read the PIE or Game worlds of this process only; a session
 * running in separate server or client processes is not visible. Errors are raised as script errors.
 */
UCLASS(Hidden)
class UVerbToolset : public UObject, public IToolsetProvider
{
	GENERATED_BODY()

public:
	/**
	 * Lists recent verb broadcasts in a play world, newest first, with a copy of each message. Recording covers every
	 * author, including ones no listener follows, and is on in PIE and Game worlds (cvar VerbToolset.TraceCapacity,
	 * default 256 per world; 0 = off, which also drops the held entries). Recording starts at the first VerbToolset tool call
	 * in the process (cvar VerbToolset.RecordFromStartup 1: at editor startup); the Note says when earlier broadcasts are missing.
	 * @param World Target world, passed as {"refPath": "<WorldPath>"} with the WorldPath of any result's WorldInfo (for example /Temp/UEDPIE_0_Untitled_0.Untitled); world names are not unique, so pass the path. A PIE, Game or Editor world. Omit it to pick the first PIE or Game world that is not a client (server or standalone), else the first client PIE world, else a client Game world.
	 * @param MessageTypeFilter Case-insensitive substring of the message struct path; empty matches all.
	 * @param MaxEntries Entries to return, 1..256.
	 * @return The entries and the world they come from; empty with a Note when there is no play world.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read"))
	static FVerbTraceResult GetRecentVerbs(UWorld* World = nullptr, const FString& MessageTypeFilter = TEXT(""), int32 MaxEntries = 50);

	/**
	 * Describes the native verb vocabulary: every FVerbMessageBase and FVerbFilter struct loaded in this process, with
	 * their reflected fields. Verbs authored through a bridge module appear only as the bridge message that wraps them. Test-only structs are
	 * left out unless bIncludeTestTypes is true: structs of a module whose name ends in "Tests", and structs declared in a
	 * header under a "Tests" folder.
	 * @param NameFilter Case-insensitive substring of the struct name or path; empty matches all.
	 * @param bIncludeFields Include each struct's reflected fields.
	 * @param MaxTypes Structs to return, 1..1000.
	 * @param bIncludeTestTypes Also list test-only structs (automation test fixtures, not used by gameplay).
	 * @return Matching structs sorted by Kind then Name, and how many test-only structs were left out.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read"))
	static FVerbVocabularyResult DescribeVerbVocabulary(const FString& NameFilter = TEXT(""), bool bIncludeFields = true, int32 MaxTypes = 100, bool bIncludeTestTypes = false);

	/**
	 * Lists the verb listeners registered in a world: kind, matched message type or filter (with its values), and
	 * participants. A native listener only hears authors that are among its participants.
	 * @param World Target world, passed as {"refPath": "<WorldPath>"} with the WorldPath of any result's WorldInfo (for example /Temp/UEDPIE_0_Untitled_0.Untitled); world names are not unique, so pass the path. A PIE, Game or Editor world. Omit it to pick the first PIE or Game world that is not a client (server or standalone), else the first client PIE world, else a client Game world.
	 * @param MessageTypeFilter Case-insensitive substring of the listener's message type, filter type or kind; empty matches all.
	 * @param MaxListeners Listeners to return, 1..500.
	 * @param MaxParticipantsPerListener Participants to list per listener, 1..64.
	 * @return Matching listeners sorted by handle name; empty with a Note when there is no play world.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read"))
	static FVerbListenerListResult ListVerbListeners(UWorld* World = nullptr, const FString& MessageTypeFilter = TEXT(""), int32 MaxListeners = 100, int32 MaxParticipantsPerListener = 16);

	/**
	 * Explains, listener by listener, why a recorded broadcast was or was not delivered: listener validity, native dispatch,
	 * exact author among the participants, type match or filter result. Filters are re-evaluated now unless the broadcast was
	 * recorded with VerbToolset.ExplainAtBroadcast 1 (then the verdicts recorded at broadcast are returned). Bridge listeners
	 * are reported as NotReproducible, and so are native listeners of a message with a resolver: the recorder never runs one.
	 * @param SequenceId Id of the broadcast, from GetRecentVerbs.
	 * @param MaxListeners Listeners to return, 1..256.
	 * @return One entry per listener in the author's bucket at broadcast or now, with notes on what could not be recovered.
	 *         When no listener is registered for the author's participant key, Listeners is empty, bNoListenerForAuthorKey is true
	 *         and a Note says so.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read"))
	static FVerbDeliveryExplanation ExplainVerbDelivery(int64 SequenceId, int32 MaxListeners = 64);

	/**
	 * Evaluates a verb filter against a verb message without a world, as dispatch would: the message is resolved first, then
	 * the filter's Evaluate and GetDelta run. Optionally resets each non-default top-level field, one at a time, to its default
	 * and re-runs the filter, marking each field whose reset alone flips the verdict (causes that need two fields changed
	 * together are not found). Refused for message types that resolve into another message.
	 * The verdict reflects only the filter struct's own Evaluate and GetDelta. FVerbFilter's default passes every message with
	 * delta 1.0, and a filter struct that leaves its matching to another system keeps that default; for it, "passed" means
	 * nothing. bMatchesBaseFilterDefault is true (with a Note) when the result cannot be told apart from that default.
	 * @param Filter A FVerbFilter child: {"_structType": "<struct path>", field: value, ...} (see DescribeVerbVocabulary).
	 * @param Message A FVerbMessageBase child in the same form.
	 * @param bExplainFields Run the per-field counterfactual (DecisiveFields).
	 * @return The verdict, the delta, whether the verdict is indistinguishable from FVerbFilter's default, and, per non-default field, whether resetting it alone flips the verdict.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read"))
	static FVerbFilterDryRunResult DryRunVerbFilter(const FInstancedStruct& Filter, const FInstancedStruct& Message, bool bExplainFields = true);

	/**
	 * Broadcasts a verb message from an author in a server or standalone PIE or Game world, as gameplay would. Refused in
	 * commandlets, editor worlds, client worlds, worlds that are not playing, for destroyed or default authors, for message
	 * types that resolve into another message, and during another broadcast. The message is sent exactly as given: the tool
	 * does not copy Author into any field of the message. Some message types carry the acting object in a field and are broadcast
	 * with another object as the author; set such fields in Message yourself.
	 * @param Message A FVerbMessageBase child: {"_structType": "<struct path>", field: value, ...}.
	 * @param Author Object path of a live object in the target world.
	 * @param World Target world, passed as {"refPath": "<WorldPath>"} with the WorldPath of any result's WorldInfo; omit it to use the author's world. Must be the author's world.
	 * @return The broadcast's trace id, the resolved author and the number of listeners that accepted it.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Execute"))
	static FVerbSendResult SendTestVerb(const FInstancedStruct& Message, UObject* Author, UWorld* World = nullptr);

	/**
	 * Shows how the verb framework sees an object: the author a broadcast from it carries, the participant it is stored as,
	 * its participant key (bucket), and the listeners that hear it exactly or only share its bucket.
	 * @param Object Object path of a live object.
	 * @param MaxListeners Listeners to return, 1..500.
	 * @return The resolution and the listeners in the object's world.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read"))
	static FVerbParticipantResolution ResolveVerbParticipant(UObject* Object, int32 MaxListeners = 100);

	/**
	 * Finds stale or suspicious listener state in a world: dead handles, invalid listeners, null, destroyed or foreign
	 * participants, listeners without participants, and participant-index entries that disagree with the listeners.
	 * @param World Target world, passed as {"refPath": "<WorldPath>"} with the WorldPath of any result's WorldInfo (for example /Temp/UEDPIE_0_Untitled_0.Untitled); world names are not unique, so pass the path. A PIE, Game or Editor world. Omit it to pick the first PIE or Game world that is not a client (server or standalone), else the first client PIE world, else a client Game world.
	 * @param MaxFindings Findings to return, 1..1000.
	 * @param bFindHandleReferencers Name the objects referencing each flagged live handle (at most 32 handles; slow).
	 * @return The findings, whether the validation ticker cleans each one, and what cannot be decided from outside.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read"))
	static FVerbStaleListenerResult FindStaleVerbListeners(UWorld* World = nullptr, int32 MaxFindings = 200, bool bFindHandleReferencers = false);

	/**
	 * Broadcast counts per message type and per author in a play world since its first broadcast (cvar VerbToolset.Stats,
	 * default 1; nothing is counted while VerbToolset.TraceCapacity is 0). There is no reset: diff two calls by
	 * TotalBroadcasts and SequenceIdAtSnapshot. Counting starts with recording, at the first VerbToolset tool call in the
	 * process; the Note says when earlier broadcasts are missing.
	 * @param World Target world, passed as {"refPath": "<WorldPath>"} with the WorldPath of any result's WorldInfo (for example /Temp/UEDPIE_0_Untitled_0.Untitled); world names are not unique, so pass the path. A PIE, Game or Editor world. Omit it to pick the first PIE or Game world that is not a client (server or standalone), else the first client PIE world, else a client Game world.
	 * @param MaxTypes Message types to return, 1..500.
	 * @param MaxAuthors Authors to return, 1..200.
	 * @return Types by count, top authors, and the totals.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read"))
	static FVerbBroadcastStatsResult GetVerbBroadcastStats(UWorld* World = nullptr, int32 MaxTypes = 50, int32 MaxAuthors = 20);
};
