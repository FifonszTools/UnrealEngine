// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MetricsTable.h"

#include "Algo/Sort.h"
#include "Internationalization/Internationalization.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/ConfigContext.h"
#include "Misc/CString.h"
#include "Misc/Parse.h"

// TraceServices
#include "TraceServices/Model/Metrics.h"

// TraceInsightsCore
#include "InsightsCore/Common/TimeUtils.h"

#define LOCTEXT_NAMESPACE "UE::Insights::Metrics::MetricsTable"

DEFINE_LOG_CATEGORY(LogInsightsMetrics);

namespace UE::Insights::Metrics
{

namespace Private
{

static const TCHAR* MetricsSection = TEXT("Insights.Metrics");
static const TCHAR* MetricsSimplifiedSection = TEXT("Insights.Metrics.Simplified");

static bool ParseStringField(const TCHAR* Line, const TCHAR* Key, FString& OutValue)
{
	if (!FParse::Value(Line, Key, OutValue))
	{
		return false;
	}
	OutValue.RemoveFromEnd(TEXT(")"));
	OutValue.TrimStartAndEndInline();
	return !OutValue.IsEmpty();
}

/** Reads Key=NSLOCTEXT(...), Key=INVTEXT(...) or Key="Text" from a struct-like config line. */
static bool ParseTextField(const TCHAR* Line, const TCHAR* Key, FText& OutValue)
{
	const TCHAR* Found = FCString::Strifind(Line, Key);
	if (!Found)
	{
		return false;
	}
	constexpr bool bRequiresQuotes = true;
	return FTextStringHelper::ReadFromBuffer(Found + FCString::Strlen(Key), OutValue, nullptr, nullptr, bRequiresQuotes) != nullptr;
}

static bool ParseDescriptor(const FString& Line, FMetricDescriptor& OutDescriptor)
{
	const TCHAR* LinePtr = *Line;
	if (!ParseStringField(LinePtr, TEXT("Name="), OutDescriptor.Name))
	{
		return false;
	}

	ParseTextField(LinePtr, TEXT("Label="), OutDescriptor.Label);
	ParseTextField(LinePtr, TEXT("Description="), OutDescriptor.Description);

	FString Value;
	if (ParseStringField(LinePtr, TEXT("Better="), Value))
	{
		OutDescriptor.Better = Value.Equals(TEXT("Lower"), ESearchCase::IgnoreCase) ? EMetricBetter::Lower
			: Value.Equals(TEXT("Higher"), ESearchCase::IgnoreCase) ? EMetricBetter::Higher
			: EMetricBetter::None;
	}
	if (ParseStringField(LinePtr, TEXT("EnumNames="), Value))
	{
		Value.ParseIntoArray(OutDescriptor.EnumNames, TEXT("|"));
	}
	return true;
}

static void MergeDescriptor(FMetricDescriptor& Into, const FMetricDescriptor& From)
{
	if (!From.Label.IsEmpty())
	{
		Into.Label = From.Label;
	}
	if (!From.Description.IsEmpty())
	{
		Into.Description = From.Description;
	}
	if (From.Better != EMetricBetter::None)
	{
		Into.Better = From.Better;
	}
	if (!From.EnumNames.IsEmpty())
	{
		Into.EnumNames = From.EnumNames;
	}
}

static FString GetMetricPrefix(FStringView Name)
{
	int32 DotIndex = INDEX_NONE;
	if (Name.FindChar(TEXT('.'), DotIndex))
	{
		return FString(Name.Left(DotIndex));
	}
	return FString(Name);
}

static FString GetMetricShortName(FStringView Name)
{
	int32 DotIndex = INDEX_NONE;
	if (Name.FindChar(TEXT('.'), DotIndex))
	{
		return FString(Name.RightChop(DotIndex + 1));
	}
	return FString(Name);
}

struct FResolvedMetric
{
	double Value = 0.0;
	/** Exact value when bIsInteger; a double only holds integers exactly up to 2^53. */
	int64 IntValue = 0;
	bool bIsInteger = false;
	FString TextValue;
	EMetricFormat Format = EMetricFormat::Count;
	FText Label;
	FText ToolTip;
	FText GroupLabel;
};

/** 2^63, exactly representable as a double; converting a double at or beyond it to int64 is undefined behavior. */
static constexpr double Int64Limit = 9223372036854775808.0;

static int64 SaturatingToInt64(double Value)
{
	if (Value >= Int64Limit)
	{
		return MAX_int64;
	}
	if (Value > -Int64Limit)
	{
		return int64(Value);
	}
	// Also NaN.
	return MIN_int64;
}

static void SetIntValue(FResolvedMetric& OutValue, int64 IntValue)
{
	OutValue.IntValue = IntValue;
	OutValue.bIsInteger = true;
	OutValue.Value = double(IntValue);
}

static int64 GetIntValue(const FResolvedMetric& Value)
{
	return Value.bIsInteger ? Value.IntValue : SaturatingToInt64(Value.Value);
}

static EMetricFormat GetFormatForUnit(TraceServices::EMetricUnit Unit)
{
	switch (Unit)
	{
	case TraceServices::EMetricUnit::Bytes:
		return EMetricFormat::Bytes;
	case TraceServices::EMetricUnit::Enum:
		return EMetricFormat::Enum;
	case TraceServices::EMetricUnit::Text:
		return EMetricFormat::Text;
	case TraceServices::EMetricUnit::Count:
	default:
		return EMetricFormat::Count;
	}
}

static FText FormatValue(const FResolvedMetric& Value, const FMetricDescriptor* Descriptor)
{
	FNumberFormattingOptions FractionalOptions;
	FractionalOptions.MaximumFractionalDigits = 2;

	switch (Value.Format)
	{
	case EMetricFormat::Bytes:
	{
		const int64 Bytes = GetIntValue(Value);
		// Negated in uint64 so MIN_int64 does not overflow.
		const uint64 Magnitude = Bytes < 0 ? 0 - uint64(Bytes) : uint64(Bytes);
		const FText Memory = FText::AsMemory(Magnitude, &FractionalOptions);
		return Bytes < 0 ? FText::Format(LOCTEXT("NegativeMemoryFmt", "-{0}"), Memory) : Memory;
	}
	case EMetricFormat::Seconds:
		return FText::FromString(FormatTimeAuto(Value.Value));
	case EMetricFormat::Enum:
	{
		const int64 EnumValue = GetIntValue(Value);
		if (Descriptor && EnumValue >= 0 && EnumValue < Descriptor->EnumNames.Num())
		{
			return FText::FromString(Descriptor->EnumNames[int32(EnumValue)]);
		}
		return FText::AsNumber(EnumValue);
	}
	case EMetricFormat::Text:
		return FText::FromString(Value.TextValue);
	case EMetricFormat::Count:
	default:
		return FText::AsNumber(GetIntValue(Value));
	}
}

static FString FormatRawValue(const FResolvedMetric& Value)
{
	if (Value.Format == EMetricFormat::Text)
	{
		return Value.TextValue;
	}
	if (Value.bIsInteger)
	{
		return LexToString(Value.IntValue);
	}
	if (Value.Value == FMath::RoundToDouble(Value.Value) && FMath::Abs(Value.Value) < Int64Limit)
	{
		return LexToString(int64(Value.Value));
	}
	return FString::SanitizeFloat(Value.Value);
}

static TSharedPtr<FMetricRow> MakeMetricRow(const FString& Name, const FResolvedMetric& Value, bool bSimplifiedMode)
{
	const FMetricDescriptor* Descriptor = FMetricsDisplayConfig::Get().FindDescriptor(Name);

	TSharedPtr<FMetricRow> Row = MakeShared<FMetricRow>();
	Row->Name = Name;
	if (!Value.Label.IsEmpty())
	{
		Row->Label = Value.Label;
	}
	else
	{
		Row->Label = Descriptor && !Descriptor->Label.IsEmpty() ? Descriptor->Label : FText::FromString(GetMetricShortName(Name));
	}
	Row->ValueText = FormatValue(Value, Descriptor);
	Row->RawValue = FormatRawValue(Value);

	TArray<FText> ToolTipLines;
	if (!Value.ToolTip.IsEmpty())
	{
		ToolTipLines.Add(Value.ToolTip);
	}
	else if (Descriptor && !Descriptor->Description.IsEmpty())
	{
		ToolTipLines.Add(Descriptor->Description);
	}
	if (!bSimplifiedMode)
	{
		ToolTipLines.Add(FText::Format(LOCTEXT("MetricNameToolTipFmt", "Name: {0}"), FText::FromString(Name)));
		ToolTipLines.Add(FText::Format(LOCTEXT("RawValueToolTipFmt", "Raw value: {0}"), FText::FromString(Row->RawValue)));
	}
	Row->ToolTip = ToolTipLines.IsEmpty() ? Row->Label : FText::Join(FText::FromString(TEXT("\n")), ToolTipLines);

	return Row;
}

static TSharedPtr<FMetricRow> MakeGroupRow(const FText& GroupText)
{
	TSharedPtr<FMetricRow> Row = MakeShared<FMetricRow>();
	Row->bIsGroupHeader = true;
	Row->Label = GroupText;
	Row->ToolTip = GroupText;
	return Row;
}

} // namespace Private

////////////////////////////////////////////////////////////////////////////////////////////////////
// FMetricsDisplayConfig
////////////////////////////////////////////////////////////////////////////////////////////////////

const FMetricsDisplayConfig& FMetricsDisplayConfig::Get()
{
	static const FMetricsDisplayConfig Config = []()
		{
			FMetricsDisplayConfig LoadedConfig;
			LoadedConfig.Load();
			return LoadedConfig;
		}();
	return Config;
}

void FMetricsDisplayConfig::Load()
{
	FString MetricsIni;
	if (!GConfig || !FConfigContext::ReadIntoGConfig().Load(TEXT("UnrealInsightsMetrics"), MetricsIni))
	{
		UE_LOGF(LogInsightsMetrics, Warning, "Could not load UnrealInsightsMetrics; metrics are shown without labels.");
		return;
	}

	TArray<FString> Lines;
	GConfig->GetArray(Private::MetricsSection, TEXT("Metric"), Lines, MetricsIni);
	for (const FString& Line : Lines)
	{
		FMetricDescriptor Descriptor;
		if (Private::ParseDescriptor(Line, Descriptor))
		{
			FMetricDescriptor& Merged = Descriptors.FindOrAdd(Descriptor.Name);
			Merged.Name = Descriptor.Name;
			Private::MergeDescriptor(Merged, Descriptor);
		}
	}

	Lines.Reset();
	GConfig->GetArray(Private::MetricsSimplifiedSection, TEXT("Metric"), Lines, MetricsIni);
	TMap<FString, int32> GroupIndexByPrefix;
	for (FString& Line : Lines)
	{
		Line.TrimQuotesInline();
		if (SimplifiedModeOrders.Contains(Line))
		{
			continue;
		}
		FSimplifiedModeOrder Order;
		Order.GroupIndex = GroupIndexByPrefix.FindOrAdd(Private::GetMetricPrefix(Line), GroupIndexByPrefix.Num());
		Order.Index = SimplifiedModeOrders.Num();
		SimplifiedModeOrders.Add(MoveTemp(Line), Order);
	}

	UE_LOGF(LogInsightsMetrics, Log, "Loaded %d metric descriptors and %d simplified mode metrics from %ls.",
		Descriptors.Num(), SimplifiedModeOrders.Num(), *MetricsIni);
}

const FMetricDescriptor* FMetricsDisplayConfig::FindDescriptor(const FString& Name) const
{
	return Descriptors.Find(Name);
}

const FMetricsDisplayConfig::FSimplifiedModeOrder* FMetricsDisplayConfig::FindSimplifiedModeOrder(const FString& Name) const
{
	return SimplifiedModeOrders.Find(Name);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void BuildMetricRows(const TraceServices::IMetricsCollection* Collection, TConstArrayView<FExtraMetric> ExtraMetrics, bool bSimplifiedMode,
	TArray<TSharedPtr<FMetricRow>>& OutRows)
{
	using namespace Private;

	OutRows.Reset();

	TMap<FString, FResolvedMetric> Values;

	if (Collection)
	{
		for (const TraceServices::FMetricValue& Metric : Collection->GetMetrics())
		{
			FResolvedMetric Value;
			Value.Format = GetFormatForUnit(Metric.Unit);
			if (Metric.TextValue)
			{
				Value.TextValue = Metric.TextValue;
			}
			else
			{
				SetIntValue(Value, Metric.Value);
			}
			Values.Add(Metric.Name, MoveTemp(Value));
		}
	}

	for (const FExtraMetric& ExtraMetric : ExtraMetrics)
	{
		FResolvedMetric Value;
		Value.Value = ExtraMetric.Value;
		Value.Format = ExtraMetric.Format;
		Value.TextValue = ExtraMetric.TextValue;
		Value.Label = ExtraMetric.Label;
		Value.ToolTip = ExtraMetric.ToolTip;
		Value.GroupLabel = ExtraMetric.GroupLabel;
		Values.Add(ExtraMetric.Name, MoveTemp(Value));
	}

	TArray<FString> RowNames;
	Values.GetKeys(RowNames);
	if (bSimplifiedMode)
	{
		const FMetricsDisplayConfig& Config = FMetricsDisplayConfig::Get();
		RowNames.RemoveAll([&Config](const FString& Name)
			{
				return Config.FindSimplifiedModeOrder(Name) == nullptr;
			});
		Algo::Sort(RowNames, [&Config](const FString& A, const FString& B)
			{
				const FMetricsDisplayConfig::FSimplifiedModeOrder& OrderA = *Config.FindSimplifiedModeOrder(A);
				const FMetricsDisplayConfig::FSimplifiedModeOrder& OrderB = *Config.FindSimplifiedModeOrder(B);
				return OrderA.GroupIndex != OrderB.GroupIndex ? OrderA.GroupIndex < OrderB.GroupIndex : OrderA.Index < OrderB.Index;
			});
	}
	else
	{
		Algo::Sort(RowNames, [](const FString& A, const FString& B)
			{
				const FString PrefixA = GetMetricPrefix(A);
				const FString PrefixB = GetMetricPrefix(B);
				return PrefixA != PrefixB ? PrefixA < PrefixB : A < B;
			});
	}

	FString CurrentGroup;
	for (const FString& Name : RowNames)
	{
		FString Group = GetMetricPrefix(Name);
		const FResolvedMetric& Value = Values.FindChecked(Name);
		if (OutRows.IsEmpty() || !Group.Equals(CurrentGroup))
		{
			OutRows.Add(MakeGroupRow(Value.GroupLabel.IsEmpty() ? FText::FromString(Group) : Value.GroupLabel));
			CurrentGroup = MoveTemp(Group);
		}
		OutRows.Add(MakeMetricRow(Name, Value, bSimplifiedMode));
	}
}

} // namespace UE::Insights::Metrics

#undef LOCTEXT_NAMESPACE
