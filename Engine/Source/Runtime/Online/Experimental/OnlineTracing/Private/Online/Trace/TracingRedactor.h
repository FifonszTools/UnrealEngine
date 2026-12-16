// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Online/Trace/TraceNameRegistry.h"
#include "Online/Trace/TraceTypes.h"
#include "Online/Trace/TracingResource.h"
#include "Online/Trace/TracingSchema.h"
#include "Templates/UniquePtr.h"

#include <atomic>

namespace UE::Online::Trace
{

struct FSpanAttributeSlot;
struct FSpanSnapshot;

/** Why the redactor dropped a value. */
enum class ETracingRedactionCause : uint8
{
	/** The class's ceiling: Unclassified or Sensitive, or Pii on the Log sink under the Shipping rule. */
	Class,
	Unresolved,
	/** No schema is registered yet, and the key is not one of OnlineTracing's own Resource keys. */
	DenyAll,
	/** The shape's default: a FreeText key with no override that keeps it. */
	Shape,
	/** A schema override for the key and the sink. */
	Schema,

	Count
};

/** What one redaction dropped, by cause. */
struct FTracingRedactionCounts
{
	uint32 Dropped[static_cast<int32>(ETracingRedactionCause::Count)] = {};

	uint32 Get(const ETracingRedactionCause Cause) const
	{
		return Dropped[static_cast<int32>(Cause)];
	}

	uint32 GetTotal() const
	{
		uint32 Total = 0;
		for (const uint32 Count : Dropped)
		{
			Total += Count;
		}
		return Total;
	}
};

/** OnlineTracing's own key for a span's error code, disposed as any other key. */
inline constexpr TAttributeKey<EAttributeType::String> ErrorTypeKey("error.type", EAttributeSensitivity::None, EAttributeShape::Identifier, 128);

/**
 * The one redaction model: each key's disposition per sink, cached per key id and sink and tagged with the schema
 * epoch. Span and event names are literals, not values: every sink keeps them in every state.
 */
class FTracingRedactor
{
public:
	/** bInDropPiiFromLog: Pii is dropped from the Log sink (the Shipping rule). */
	FTracingRedactor(const FTraceNameRegistry& InRegistry, bool bInDropPiiFromLog);
	~FTracingRedactor();

	FTracingRedactor(const FTracingRedactor&) = delete;
	FTracingRedactor& operator=(const FTracingRedactor&) = delete;

	/**
	 * Once, on the game thread: ends the deny-all state and starts a new schema epoch, so every cached entry is decided
	 * again. A repeat or invalid override is left out with one Warning. False when one is published already.
	 */
	bool PublishSchema(const FTracingSchema& Schema);

	/** Any thread. */
	bool IsSchemaReady() const;

	/** From one read, so the two agree; any thread. */
	bool ReadSchemaState(FStringView& OutUrl) const;

	/** Empty before one is published. */
	FString GetSchemaUrl() const;

	/** A view into the published schema, never freed in production: allocates nothing. */
	FStringView GetSchemaUrlView() const;

	/** One entry per key id and sink, made with it. */
	SIZE_T GetTableBytes() const
	{
		return static_cast<SIZE_T>(NumTableKeys) * NumTracingSinks * sizeof(std::atomic<uint32>);
	}

	/** After the checks PublishSchema logs; 0 before one is published. */
	int32 GetNumOverrides() const;

	/**
	 * Why it drops, in order: the class's ceiling, the deny-all state, then an override or the shape's default. No
	 * lock.
	 */
	ETracingDisposition Decide(FAnsiStringView Name, EAttributeSensitivity Sensitivity, EAttributeShape Shape, ETracingSink Sink, ETracingRedactionCause& OutCause) const;

	/** As Decide; the deny-all state lets through only OnlineTracing's own five keys, by exact name. */
	ETracingDisposition DecideResourceEntry(const FTracingResource::FEntry& Entry, ETracingSink Sink, ETracingRedactionCause& OutCause) const;

	/** Allocates; on the game thread. */
	void RedactResource(ETracingSink Sink, const FTracingResource& Resource, FTracingResource& Out) const;

	/** Cached per id and sink; an id that does not resolve drops. */
	ETracingDisposition DecideKey(FAttributeKeyId Key, ETracingSink Sink, ETracingRedactionCause& OutCause) const;

	/** In place, zeroing dropped values' bytes; clears the error code when error.type drops. Allocates nothing. */
	void Redact(ETracingSink Sink, FSpanSnapshot& Snapshot, FTracingRedactionCounts& OutCounts) const;

	/** Exactly, case-sensitively; the deny-all state keeps these in a Resource and nowhere else. */
	static bool IsOwnResourceKey(FAnsiStringView Name);

private:
	/** Ensures when not: every decision for a sink out of range drops. */
	static bool IsSinkInRange(ETracingSink Sink);

	/** Only a Resource entry may pass the deny-all state. */
	enum class EValueKind : uint8
	{
		Attribute,
		ResourceEntry,
	};

	ETracingDisposition DecideFor(EValueKind Kind, FAnsiStringView Name, EAttributeSensitivity Sensitivity, EAttributeShape Shape, ETracingSink Sink, ETracingRedactionCause& OutCause) const;

	/** Never changed once published. */
	struct FSchemaState;

	static bool FindOverride(const FSchemaState& State, FAnsiStringView Name, ETracingSink Sink, ETracingDisposition& OutDisposition);

	const FTraceNameRegistry& Registry;
	const bool bDropPiiFromLog;
	/** Null until a schema is published; never freed in production. */
	std::atomic<FSchemaState*> Schema = nullptr;
	/**
	 * Per key id and sink: disposition and cause, tagged with the schema epoch. Not tagged with the registry's epoch,
	 * which reuses ids: only tests start one.
	 */
	TUniquePtr<std::atomic<uint32>[]> Table;
	int32 NumTableKeys = 0;
	std::atomic<uint32> SchemaEpoch = 1;
};

} // UE::Online::Trace
