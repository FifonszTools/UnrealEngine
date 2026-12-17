// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Online/Trace/TracingRedactor.h"

#include "Algo/AllOf.h"
#include "Logging/StructuredLog.h"
#include "Online/Trace/OnlineTracingLog.h"
#include "Containers/StringConv.h"
#include "HAL/UnrealMemory.h"
#include "Online/Trace/SpanPool.h"

#include <atomic>
#include <initializer_list>

// FTracingRedactor: schema overrides it ignores.
#define UE_ONLINE_TRACE_REDACTOR_LOGFMT(Level, EventName, Fmt, ...) \
	UE_ONLINE_TRACE_LOGFMT_IMPL(Level, "Redactor", EventName, Fmt, ##__VA_ARGS__)

namespace UE::Online::Trace
{

namespace
{
	/** The schema epoch above the cause and the disposition. */
	constexpr uint32 PackEntry(const uint32 Epoch, const ETracingRedactionCause Cause, const ETracingDisposition Disposition)
	{
		return (Epoch << 8) | (static_cast<uint32>(Cause) << 1) | static_cast<uint32>(Disposition);
	}
}

struct FTracingRedactor::FSchemaState
{
	/** Its key as narrow text, as keys are registered. */
	struct FOverride
	{
		TArray<ANSICHAR> Key;
		ETracingSink Sink = ETracingSink::Log;
		ETracingDisposition Disposition = ETracingDisposition::Drop;
	};

	FString SchemaUrl;
	TArray<FOverride> Overrides;
};

FTracingRedactor::FTracingRedactor(const FTraceNameRegistry& InRegistry, const bool bInDropPiiFromLog)
	: Registry(InRegistry)
	, bDropPiiFromLog(bInDropPiiFromLog)
	// Made once, so a sink's lookups allocate nothing.
	, NumTableKeys(InRegistry.GetMaxEntries(ETraceNamePartition::AttributeKey) + 1)
{
	Table = MakeUnique<std::atomic<uint32>[]>(static_cast<SIZE_T>(NumTableKeys) * NumTracingSinks);
}

FTracingRedactor::~FTracingRedactor()
{
	// Only tests free a provider.
	delete Schema.load(std::memory_order_acquire);
}

bool FTracingRedactor::PublishSchema(const FTracingSchema& InSchema)
{
	if (Schema.load(std::memory_order_acquire) != nullptr)
	{
		return false;
	}
	FSchemaState* const Made = new FSchemaState();
	Made->SchemaUrl = InSchema.SchemaUrl;
	for (const FTracingKeyDisposition& Each : InSchema.Overrides)
	{
		// An override that could never match is refused aloud, not kept silently.
		const auto Narrow = StringCast<ANSICHAR>(*Each.Key, Each.Key.Len());
		const FAnsiStringView Key(Narrow.Get(), Narrow.Length());
		const bool bRegistrable = !Each.Key.IsEmpty() && Each.Key.Len() <= FTraceNameRegistry::MaxNameLength
			&& Algo::AllOf(Each.Key, [](const TCHAR Char) { return Char >= TEXT(' ') && Char <= TEXT('~'); });
		const int32 SinkIndex = static_cast<int32>(Each.Sink);
		const ANSICHAR* Reason = nullptr;
		if (!bRegistrable)
		{
			Reason = "InvalidKey";
		}
		else if (SinkIndex < 0 || SinkIndex >= NumTracingSinks)
		{
			Reason = "SinkOutOfRange";
		}
		else if (Made->Overrides.ContainsByPredicate([Key, &Each](const FSchemaState::FOverride& Kept)
			{
				return Kept.Sink == Each.Sink && Key.Equals(FAnsiStringView(Kept.Key.GetData(), Kept.Key.Num()), ESearchCase::CaseSensitive);
			}))
		{
			Reason = "Repeated";
		}
		if (Reason)
		{
			UE_ONLINE_TRACE_REDACTOR_LOGFMT(Warning, "schema_override_ignored", "Reason=[{reason}], Key=[{key}], Sink=[{sink}]",
				Reason, Each.Key, SinkIndex);
			continue;
		}
		FSchemaState::FOverride& Override = Made->Overrides.AddDefaulted_GetRef();
		Override.Key.Append(Key.GetData(), Key.Len());
		Override.Sink = Each.Sink;
		// Only Keep keeps: any other value, such as one read from data, drops.
		Override.Disposition = Each.Disposition == ETracingDisposition::Keep ? ETracingDisposition::Keep : ETracingDisposition::Drop;
	}
	FSchemaState* Expected = nullptr;
	if (!Schema.compare_exchange_strong(Expected, Made, std::memory_order_release, std::memory_order_acquire))
	{
		delete Made;
		return false;
	}
	// After the schema, so a sink that sees the new epoch sees the schema too.
	SchemaEpoch.fetch_add(1, std::memory_order_release);
	return true;
}

bool FTracingRedactor::IsSinkInRange(const ETracingSink Sink)
{
	const int32 Index = static_cast<int32>(Sink);
	return ensureMsgf(Index >= 0 && Index < NumTracingSinks, TEXT("OnlineTracing's redactor was asked about a sink out of range; every value drops for it. Sink=[%d]"), Index);
}

FStringView FTracingRedactor::GetSchemaUrlView() const
{
	const FSchemaState* const State = Schema.load(std::memory_order_acquire);
	return State ? FStringView(State->SchemaUrl) : FStringView();
}

int32 FTracingRedactor::GetNumOverrides() const
{
	const FSchemaState* const State = Schema.load(std::memory_order_acquire);
	return State ? State->Overrides.Num() : 0;
}

bool FTracingRedactor::ReadSchemaState(FStringView& OutUrl) const
{
	const FSchemaState* const State = Schema.load(std::memory_order_acquire);
	OutUrl = State ? FStringView(State->SchemaUrl) : FStringView();
	return State != nullptr;
}

bool FTracingRedactor::IsSchemaReady() const
{
	return Schema.load(std::memory_order_acquire) != nullptr;
}

FString FTracingRedactor::GetSchemaUrl() const
{
	const FSchemaState* const State = Schema.load(std::memory_order_acquire);
	return State ? State->SchemaUrl : FString();
}

bool FTracingRedactor::IsOwnResourceKey(const FAnsiStringView Name)
{
	for (const TAttributeKey<EAttributeType::String>* const Own : { &ResourceAttributes::ServiceName, &ResourceAttributes::ServiceInstanceId, &ResourceAttributes::TelemetrySdkName,
		&ResourceAttributes::TelemetrySdkLanguage, &ResourceAttributes::TelemetrySdkVersion })
	{
		if (Name.Equals(Own->GetName(), ESearchCase::CaseSensitive))
		{
			return true;
		}
	}
	return false;
}

bool FTracingRedactor::FindOverride(const FSchemaState& State, const FAnsiStringView Name, const ETracingSink Sink, ETracingDisposition& OutDisposition)
{
	for (const FSchemaState::FOverride& Override : State.Overrides)
	{
		if (Override.Sink == Sink && Name.Equals(FAnsiStringView(Override.Key.GetData(), Override.Key.Num()), ESearchCase::CaseSensitive))
		{
			OutDisposition = Override.Disposition;
			return true;
		}
	}
	return false;
}

ETracingDisposition FTracingRedactor::Decide(const FAnsiStringView Name, const EAttributeSensitivity Sensitivity, const EAttributeShape Shape, const ETracingSink Sink, ETracingRedactionCause& OutCause) const
{
	return DecideFor(EValueKind::Attribute, Name, Sensitivity, Shape, Sink, OutCause);
}

ETracingDisposition FTracingRedactor::DecideResourceEntry(const FTracingResource::FEntry& Entry, const ETracingSink Sink, ETracingRedactionCause& OutCause) const
{
	return DecideFor(EValueKind::ResourceEntry, Entry.Name, Entry.Sensitivity, Entry.Shape, Sink, OutCause);
}

void FTracingRedactor::RedactResource(const ETracingSink Sink, const FTracingResource& Resource, FTracingResource& Out) const
{
	for (const FTracingResource::FEntry& Entry : Resource.GetEntries())
	{
		ETracingRedactionCause Cause = ETracingRedactionCause::Count;
		if (DecideResourceEntry(Entry, Sink, Cause) == ETracingDisposition::Keep)
		{
			FTracingResource::FEntry Kept = Entry;
			Out.Set(MoveTemp(Kept));
		}
	}
}

ETracingDisposition FTracingRedactor::DecideFor(const EValueKind Kind, const FAnsiStringView Name, const EAttributeSensitivity Sensitivity, const EAttributeShape Shape, const ETracingSink Sink,
	ETracingRedactionCause& OutCause) const
{
	if (!IsSinkInRange(Sink))
	{
		OutCause = ETracingRedactionCause::Class;
		return ETracingDisposition::Drop;
	}
	// A ceiling nothing raises.
	if (Sensitivity == EAttributeSensitivity::Unclassified || Sensitivity == EAttributeSensitivity::Sensitive
		|| (Sensitivity == EAttributeSensitivity::Pii && Sink == ETracingSink::Log && bDropPiiFromLog))
	{
		OutCause = ETracingRedactionCause::Class;
		return ETracingDisposition::Drop;
	}
	const FSchemaState* const State = Schema.load(std::memory_order_acquire);
	if (!State)
	{
		// A span or event attribute with an own key's name drops as any other.
		if (!(Kind == EValueKind::ResourceEntry && IsOwnResourceKey(Name)))
		{
			OutCause = ETracingRedactionCause::DenyAll;
			return ETracingDisposition::Drop;
		}
	}
	else
	{
		ETracingDisposition Override = ETracingDisposition::Drop;
		if (FindOverride(*State, Name, Sink, Override))
		{
			OutCause = ETracingRedactionCause::Schema;
			return Override;
		}
	}
	if (Shape == EAttributeShape::FreeText)
	{
		OutCause = ETracingRedactionCause::Shape;
		return ETracingDisposition::Drop;
	}
	return ETracingDisposition::Keep;
}

ETracingDisposition FTracingRedactor::DecideKey(const FAttributeKeyId Key, const ETracingSink Sink, ETracingRedactionCause& OutCause) const
{
	if (!IsSinkInRange(Sink))
	{
		OutCause = ETracingRedactionCause::Class;
		return ETracingDisposition::Drop;
	}
	const int32 Index = Key.GetValue();
	const uint32 Epoch = SchemaEpoch.load(std::memory_order_acquire);
	std::atomic<uint32>* const Entry = Index > 0 && Index < NumTableKeys ? &Table[static_cast<SIZE_T>(Index) * NumTracingSinks + static_cast<int32>(Sink)] : nullptr;
	if (Entry)
	{
		const uint32 Cached = Entry->load(std::memory_order_relaxed);
		if ((Cached >> 8) == Epoch)
		{
			OutCause = static_cast<ETracingRedactionCause>((Cached >> 1) & 0x7F);
			return static_cast<ETracingDisposition>(Cached & 1);
		}
	}
	FTraceNameRegistry::FAttributeKeyInfo Info;
	if (!Registry.ResolveAttributeKey(Key, Info))
	{
		OutCause = ETracingRedactionCause::Unresolved;
		return ETracingDisposition::Drop;
	}
	ETracingRedactionCause Cause = ETracingRedactionCause::Count;
	const ETracingDisposition Disposition = Decide(Registry.Resolve(Key), Info.Sensitivity, Info.Shape, Sink, Cause);
	if (Entry)
	{
		Entry->store(PackEntry(Epoch, Cause, Disposition), std::memory_order_relaxed);
	}
	OutCause = Cause;
	return Disposition;
}

void FTracingRedactor::Redact(const ETracingSink Sink, FSpanSnapshot& Snapshot, FTracingRedactionCounts& OutCounts) const
{
	// A dropped string's bytes are zeroed where they lie.
	const auto Keeps = [this, Sink, &Snapshot, &OutCounts](const FSpanAttributeSlot& Attribute)
	{
		ETracingRedactionCause Cause = ETracingRedactionCause::Count;
		if (DecideKey(Attribute.Key, Sink, Cause) == ETracingDisposition::Keep)
		{
			return true;
		}
		++OutCounts.Dropped[static_cast<int32>(Cause)];
		if (Attribute.Type == EAttributeType::String && Attribute.ValueOffset + Attribute.ValueLength <= Snapshot.Values.Num())
		{
			FMemory::Memzero(Snapshot.Values.GetData() + Attribute.ValueOffset, Attribute.ValueLength);
		}
		return false;
	};
	// The entries past the end are zeroed, so no dropped key or number stays behind.
	const auto ZeroTail = [](TArray<FSpanAttributeSlot>& Attributes, const int32 NumKept)
	{
		FMemory::Memzero(Attributes.GetData() + NumKept, (Attributes.Num() - NumKept) * sizeof(FSpanAttributeSlot));
		Attributes.SetNum(NumKept, EAllowShrinking::No);
	};
	int32 NumKept = 0;
	for (int32 Index = 0; Index < Snapshot.Attributes.Num(); ++Index)
	{
		if (Keeps(Snapshot.Attributes[Index]))
		{
			Snapshot.Attributes[NumKept++] = Snapshot.Attributes[Index];
		}
	}
	ZeroTail(Snapshot.Attributes, NumKept);
	// Each event's attributes follow the last's, in order, so they compact in place too.
	TArray<FSpanAttributeSlot>& EventAttributes = Snapshot.EventAttributes;
	int32 NumEventKept = 0;
	for (FSpanEventSlot& Event : Snapshot.Events)
	{
		const int32 First = Event.FirstAttribute;
		const int32 End = FMath::Min<int32>(First + Event.NumAttributes, EventAttributes.Num());
		Event.FirstAttribute = static_cast<uint8>(NumEventKept);
		uint8 NumKeptForEvent = 0;
		for (int32 Index = First; Index < End; ++Index)
		{
			if (Keeps(EventAttributes[Index]))
			{
				EventAttributes[NumEventKept++] = EventAttributes[Index];
				++NumKeptForEvent;
			}
		}
		Event.NumAttributes = NumKeptForEvent;
	}
	ZeroTail(EventAttributes, NumEventKept);
	if (Snapshot.ErrorCode.IsValid())
	{
		ETracingRedactionCause Cause = ETracingRedactionCause::Count;
		if (Decide(ErrorTypeKey.GetName(), ErrorTypeKey.GetSensitivity(), ErrorTypeKey.GetShape(), Sink, Cause) == ETracingDisposition::Drop)
		{
			++OutCounts.Dropped[static_cast<int32>(Cause)];
			Snapshot.ErrorCode = FErrorCodeId();
		}
	}
}

} // UE::Online::Trace

#undef UE_ONLINE_TRACE_REDACTOR_LOGFMT
