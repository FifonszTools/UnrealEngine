// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Internationalization/Text.h"
#include "Logging/LogMacros.h"
#include "Templates/SharedPointer.h"

namespace TraceServices
{
	class IMetricsCollection;
}

DECLARE_LOG_CATEGORY_EXTERN(LogInsightsMetrics, Log, All);

namespace UE::Insights::Metrics
{

enum class EMetricFormat : uint8
{
	Bytes,
	Count,
	Seconds,
	Enum,
	Text,
};

/** Which direction of change is an improvement. */
enum class EMetricBetter : uint8
{
	None,
	Lower,
	Higher,
};

struct FMetricDescriptor
{
	FString Name;
	FText Label;
	FText Description;
	EMetricBetter Better = EMetricBetter::None;
	TArray<FString> EnumNames;
};

/** Display config from UnrealInsightsMetrics.ini: [Insights.Metrics] labels, merged per name, and the [Insights.Metrics.Simplified] allowlist. */
class FMetricsDisplayConfig
{
public:
	struct FSimplifiedModeOrder
	{
		int32 GroupIndex = 0;
		int32 Index = 0;
	};

	static const FMetricsDisplayConfig& Get();

	const FMetricDescriptor* FindDescriptor(const FString& Name) const;
	const FSimplifiedModeOrder* FindSimplifiedModeOrder(const FString& Name) const;

private:
	void Load();

	TMap<FString, FMetricDescriptor> Descriptors;
	TMap<FString, FSimplifiedModeOrder> SimplifiedModeOrders;
};

/** A value computed by the caller, shown alongside the traced metrics. */
struct FExtraMetric
{
	FString Name;
	double Value = 0.0;
	EMetricFormat Format = EMetricFormat::Count;
	/** The value of an EMetricFormat::Text metric. */
	FString TextValue;
	/** When set, replace the config's label and description. */
	FText Label;
	FText ToolTip;
	/** When set, the header of the metric's group instead of its name prefix, taken from the group's first metric. */
	FText GroupLabel;
};

struct FMetricRow
{
	FString Name;
	FText Label;
	FText ToolTip;
	FText ValueText;
	FString RawValue;
	bool bIsGroupHeader = false;
};

/**
 * Builds the rows for a collection (may be null) and the extra metrics, grouped by name prefix.
 * Simplified mode lists only the allowlist, in its order.
 */
void BuildMetricRows(const TraceServices::IMetricsCollection* Collection, TConstArrayView<FExtraMetric> ExtraMetrics, bool bSimplifiedMode,
	TArray<TSharedPtr<FMetricRow>>& OutRows);

} // namespace UE::Insights::Metrics
