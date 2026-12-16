// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Concepts/ConvertibleTo.h"
#include "Concepts/DerivedFrom.h"
#include "Concepts/SameAs.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Misc/AssertionMacros.h"
#include "Misc/Optional.h"
#include "Online/Trace/AttributeKey.h"
#include "Online/Trace/SpanContext.h"
#include "Online/Trace/SpanName.h"
#include "Online/Trace/SpanRecorder.h"
#include "Online/Trace/Test/ScopedTestTraceProvider.h"
#include "Online/Trace/TraceIds.h"
#include "Online/Trace/TraceProvider.h"
#include "Online/Trace/TraceScope.h"
#include "Online/Trace/TraceTypes.h"
#include "Templates/Tuple.h"

#include <type_traits>

// A factory runs the contract suite in SpanContractSuite.h against one provider. It has a default constructor,
// installs its provider for its lifetime and restores the previous one, and offers what CSpanContractFactory names:
// - RecorderType: the recorder its provider's spans write to (ISpanRecorder when it installs none), whose
//   SetAttribute and AddEvent overrides must be private, as CRecorderWritesArePrivate checks.
// - static constexpr bool bRecords: whether roots in an enabled scope record; only then are the cases that read what
//   was recorded registered.
// - static GetName(): the name failures are reported under.
// - EnableScope(Scope): asks the provider to record spans from Scope.
// - GetRootState(), GetChildState(): the state a root and a child reach in an enabled scope.
// - FindRecorded(Context), GetNumRecorded(): what the provider recorded.
// - LimitStorage(MaxAttributesPerSpan, MaxEventsPerSpan), LimitSpans(MaxSpans): limits the provider's storage, or
//   returns false when the provider has none to limit.
// UE_ONLINE_TRACE_REGISTER_CONTRACT_SUITE(Factory), or UE_ONLINE_TRACE_REGISTER_RECORDING_CONTRACT_SUITE(Factory) for a factory
// that records, registers the suite as test cases for it.

namespace UE::Online::Trace::Contract
{

/** The state a span is expected to reach under a provider. */
enum class EExpectedSpanState : uint8
{
	/** Carries nothing. */
	Null,
	/** Carries its parent's context, unchanged. */
	PassThrough,
	/** Records, under its own new context. */
	Recording,
};

/** What a contract case can read back about an event the provider recorded. */
struct FRecordedEventView
{
	FString Name;
	/** Int64 attributes by key name, one entry per key. */
	TArray<TTuple<FString, int64>> Int64Attributes;
};

/** What a contract case can read back about a span the provider recorded. */
struct FRecordedSpanView
{
	FSpanId ParentSpanId;
	ESpanStatus Status = ESpanStatus::Unset;
	FString ErrorCode;
	bool bEnded = false;
	/** Int64 attributes by key name, one entry per key. */
	TArray<TTuple<FString, int64>> Int64Attributes;
	/** Attributes of every type. */
	int32 NumAttributes = 0;
	/** In the order they were added. */
	TArray<FRecordedEventView> Events;
	int32 NumDroppedAttributes = 0;
	int32 NumDroppedEvents = 0;
};

/** True when code outside the write path can call RecorderType's SetAttribute, which only Private::FSpanAccess may. */
template <typename RecorderType>
concept CSetAttributeCallableOutsideWritePath = requires(RecorderType& Recorder, const FSpanRecordId Id, const FSpanAttribute& Attribute)
{
	Recorder.SetAttribute(Id, Attribute);
};

/** True when code outside the write path can call RecorderType's AddEvent, which only Private::FSpanAccess may. */
template <typename RecorderType>
concept CAddEventCallableOutsideWritePath = requires(RecorderType& Recorder, const FSpanRecordId Id, const FSpanName Name, const TConstArrayView<FSpanAttribute> Attributes)
{
	Recorder.AddEvent(Id, Name, Attributes);
};

/**
 * A recorder whose SetAttribute and AddEvent only the write path reaches. A public override would let a named
 * FSpanAttribute, which may view a temporary string that has since gone, reach the recorder in a later statement.
 */
template <typename RecorderType>
concept CRecorderWritesArePrivate = UE::CDerivedFrom<RecorderType, ISpanRecorder>
	&& !CSetAttributeCallableOutsideWritePath<RecorderType>
	&& !CAddEventCallableOutsideWritePath<RecorderType>;

/** What the contract suite needs from a factory; both registration macros assert it. */
template <typename FactoryType>
concept CSpanContractFactory = std::is_default_constructible_v<FactoryType>
	&& requires(FactoryType& Factory, const FactoryType& ConstFactory, const FTraceScope& Scope, const FSpanContext& Context)
	{
		requires UE::CDerivedFrom<typename FactoryType::RecorderType, ISpanRecorder>;
		requires std::is_same_v<decltype(FactoryType::bRecords), const bool>;
		{ FactoryType::GetName() } -> UE::CConvertibleTo<const ANSICHAR*>;
		Factory.EnableScope(Scope);
		{ ConstFactory.GetRootState() } -> UE::CSameAs<EExpectedSpanState>;
		{ ConstFactory.GetChildState() } -> UE::CSameAs<EExpectedSpanState>;
		{ ConstFactory.FindRecorded(Context) } -> UE::CSameAs<TOptional<FRecordedSpanView>>;
		{ ConstFactory.GetNumRecorded() } -> UE::CSameAs<int32>;
		{ Factory.LimitStorage(1, 1) } -> UE::CSameAs<bool>;
		{ Factory.LimitSpans(1) } -> UE::CSameAs<bool>;
	};

/** Runs the suite with no provider installed: roots are Null, children pass their parent through, and nothing is recorded. */
class FNoProviderFactory
{
public:
	/** No provider records, so spans reach no recorder but through the interface itself. */
	using RecorderType = ISpanRecorder;
	static constexpr bool bRecords = false;

	FNoProviderFactory()
		: PreviousProvider(SetTraceProvider(nullptr))
	{
	}

	~FNoProviderFactory()
	{
		ITraceProvider* const Removed = SetTraceProvider(PreviousProvider);
		checkf(Removed == nullptr, TEXT("A provider was installed during a contract case run with no provider, and was still installed after it."));
	}

	FNoProviderFactory(const FNoProviderFactory&) = delete;
	FNoProviderFactory& operator=(const FNoProviderFactory&) = delete;

	static const ANSICHAR* GetName()
	{
		return "No provider";
	}

	/** Asks the provider to record spans from Scope; without a provider every scope stays disabled. */
	void EnableScope(const FTraceScope& Scope)
	{
	}

	EExpectedSpanState GetRootState() const
	{
		return EExpectedSpanState::Null;
	}

	EExpectedSpanState GetChildState() const
	{
		return EExpectedSpanState::PassThrough;
	}

	/** The recorded span with this context, if the provider recorded one. */
	TOptional<FRecordedSpanView> FindRecorded(const FSpanContext& Context) const
	{
		return {};
	}

	int32 GetNumRecorded() const
	{
		return 0;
	}

	bool LimitStorage(const int32 MaxAttributesPerSpan, const int32 MaxEventsPerSpan)
	{
		return false;
	}

	bool LimitSpans(const int32 MaxSpans)
	{
		return false;
	}

private:
	ITraceProvider* PreviousProvider;
};

/** The in-memory test recorder, installed with every scope disabled until a case enables one. */
class FRecorderFactory
{
public:
	using RecorderType = Test::FRecordingTraceProvider;
	static constexpr bool bRecords = true;

	FRecorderFactory()
	{
		Fixture->SetAllScopesEnabled(false);
	}

	FRecorderFactory(const FRecorderFactory&) = delete;
	FRecorderFactory& operator=(const FRecorderFactory&) = delete;

	static const ANSICHAR* GetName()
	{
		return "Recorder";
	}

	void EnableScope(const FTraceScope& Scope)
	{
		Fixture->SetScopeEnabled(Scope.GetName(), true);
	}

	EExpectedSpanState GetRootState() const
	{
		return EExpectedSpanState::Recording;
	}

	EExpectedSpanState GetChildState() const
	{
		return EExpectedSpanState::Recording;
	}

	TOptional<FRecordedSpanView> FindRecorded(const FSpanContext& Context) const
	{
		const Test::FRecordedSpan* const Span = Fixture.Get().FindSpan(Context);
		if (!Span)
		{
			return {};
		}

		FRecordedSpanView View;
		View.ParentSpanId = Span->ParentSpanId;
		View.Status = Span->Status;
		View.ErrorCode = Span->ErrorCode;
		View.bEnded = Span->bEnded;
		View.Int64Attributes = GetInt64Attributes(Span->Attributes);
		View.NumAttributes = Span->Attributes.Num();
		for (const Test::FRecordedEvent& Event : Span->Events)
		{
			View.Events.Add(FRecordedEventView{ Event.Name, GetInt64Attributes(Event.Attributes) });
		}
		View.NumDroppedAttributes = Span->NumDroppedAttributes;
		View.NumDroppedEvents = Span->NumDroppedEvents;
		return View;
	}

	int32 GetNumRecorded() const
	{
		return Fixture.Get().GetNumSpans();
	}

	bool LimitStorage(const int32 MaxAttributesPerSpan, const int32 MaxEventsPerSpan)
	{
		Fixture->SetPerSpanCapacity(MaxAttributesPerSpan, MaxEventsPerSpan);
		return true;
	}

	bool LimitSpans(const int32 MaxSpans)
	{
		Fixture->SetMaxSpans(MaxSpans);
		return true;
	}

private:
	static TArray<TTuple<FString, int64>> GetInt64Attributes(const TArray<Test::FRecordedAttribute>& Attributes)
	{
		TArray<TTuple<FString, int64>> Int64Attributes;
		for (const Test::FRecordedAttribute& Attribute : Attributes)
		{
			if (Attribute.Value.IsType<int64>())
			{
				Int64Attributes.Emplace(Attribute.Name, Attribute.Value.Get<int64>());
			}
		}
		return Int64Attributes;
	}

	Test::FScopedTestTraceProvider Fixture;
};

} // UE::Online::Trace::Contract
