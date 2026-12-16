// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ContractFactories.h"
#include "CoreTypes.h"
#include "Misc/Optional.h"
#include "Online/Trace/SpanContext.h"
#include "Online/Trace/SpanRecorder.h"
#include "Online/Trace/TraceProvider.h"
#include "Online/Trace/TraceScope.h"
#include "SpanContractSuite.h"
#include "TestHarness.h"

UE_ONLINE_TRACE_REGISTER_CONTRACT_SUITE(FNoProviderFactory)
UE_ONLINE_TRACE_REGISTER_RECORDING_CONTRACT_SUITE(FRecorderFactory)
UE_ONLINE_TRACE_REGISTER_RECORDING_CONTRACT_SUITE(FPoolFactory)

namespace UE::Online::Trace::Contract
{

namespace
{
	/** Declares what CSpanContractFactory names, with the types it names: the control for the factories below. */
	struct FFactoryShape
	{
		using RecorderType = ISpanRecorder;
		static constexpr bool bRecords = false;
		static const ANSICHAR* GetName();
		void EnableScope(const FTraceScope& Scope);
		EExpectedSpanState GetRootState() const;
		EExpectedSpanState GetChildState() const;
		TOptional<FRecordedSpanView> FindRecorded(const FSpanContext& Context) const;
		int32 GetNumRecorded() const;
		bool LimitStorage(int32 MaxAttributesPerSpan, int32 MaxEventsPerSpan);
		bool LimitSpans(int32 MaxSpans);
	};

	// Each factory below breaks one requirement, with a type each check must refuse.
	struct FProviderIsNotARecorder : FFactoryShape
	{
		using RecorderType = ITraceProvider;
	};

	struct FRecordsIsNotAConstant : FFactoryShape
	{
		bool bRecords = false;
	};

	struct FNameIsNotText : FFactoryShape
	{
		static int32 GetName();
	};

	struct FRootStateIsAByte : FFactoryShape
	{
		uint8 GetRootState() const;
	};

	struct FChildStateIsAReference : FFactoryShape
	{
		const EExpectedSpanState& GetChildState() const;
	};

	struct FFindsAViewNotAnOptional : FFactoryShape
	{
		FRecordedSpanView FindRecorded(const FSpanContext& Context) const;
	};

	struct FCountsInInt64 : FFactoryShape
	{
		int64 GetNumRecorded() const;
	};

	struct FLimitStorageReturnsInt : FFactoryShape
	{
		int32 LimitStorage(int32 MaxAttributesPerSpan, int32 MaxEventsPerSpan);
	};

	struct FLimitSpansReturnsInt : FFactoryShape
	{
		int32 LimitSpans(int32 MaxSpans);
	};

	static_assert(CSpanContractFactory<FFactoryShape>);
	static_assert(!CSpanContractFactory<FProviderIsNotARecorder>);
	static_assert(!CSpanContractFactory<FRecordsIsNotAConstant>);
	static_assert(!CSpanContractFactory<FNameIsNotText>);
	static_assert(!CSpanContractFactory<FRootStateIsAByte>);
	static_assert(!CSpanContractFactory<FChildStateIsAReference>);
	static_assert(!CSpanContractFactory<FFindsAViewNotAnOptional>);
	static_assert(!CSpanContractFactory<FCountsInInt64>);
	static_assert(!CSpanContractFactory<FLimitStorageReturnsInt>);
	static_assert(!CSpanContractFactory<FLimitSpansReturnsInt>);
}

} // UE::Online::Trace::Contract
