// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Internationalization/Text.h"
#include "Misc/Variant.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"
#include "WFCoreRecord.h"
#include "WFQueryTermTypes.h"
#include "WFTypes.generated.h"

/** One widget located by a Widget Finder query. */
USTRUCT(BlueprintType)
struct FWidgetFinderQueryMatch
{
	GENERATED_BODY()

	/** Pass to the WidgetExecutor tools (Click, Type, ...) to act on this widget, eg: "q_12". */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	FName Ref;

	/**
	 * The fields the request asked for, as typed values keyed by lowercase field name.
	 * GetQuerySyntax lists every field and its type. A meta field such as displaytext is absent on widgets that do
	 * not carry it, and a layered brush field returns one key per layer: brushname, brushname_1...
	 * String keys rather than FName, because cooked builds do not preserve an FName's case.
	 */
	UPROPERTY(meta = (PythonReadOnly))
	TMap<FString, FVariant> Fields;
};

/** Inputs to Query. A struct so the tool can gain options without changing its signature. */
USTRUCT(BlueprintType)
struct FWidgetFinderQueryRequest
{
	GENERATED_BODY()

	/** Widget Finder query. GetQuerySyntax returns the grammar, generated from the parser's own term registry. */
	UPROPERTY(BlueprintReadWrite, Category = "WidgetFinder")
	FString Query;

	/** Maximum matches to return in this page, or -1 for no limit. */
	UPROPERTY(BlueprintReadWrite, Category = "WidgetFinder")
	int32 Limit = 50;

	/** Matches to skip before this page. Paginate by advancing in steps of Limit, up to TotalMatchCount. */
	UPROPERTY(BlueprintReadWrite, Category = "WidgetFinder")
	int32 Offset = 0;

	/**
	 * Fields each match returns, by name. GetQuerySyntax lists every requestable field.
	 * Setting it replaces this default list, and an empty list returns only refs.
	 */
	UPROPERTY(BlueprintReadWrite, Category = "WidgetFinder")
	TArray<FName> Fields = {
		UE::WidgetFinder::Field::Type,
		UE::WidgetFinder::Field::Name,
		UE::WidgetFinder::Field::X,
		UE::WidgetFinder::Field::Y,
		UE::WidgetFinder::Field::AbsWidth,
		UE::WidgetFinder::Field::AbsHeight,
		UE::WidgetFinder::Field::Visible,
		UE::WidgetFinder::Field::Detached,
	};
};

/**
 * Inputs to WaitForQuery. Query/Limit/Offset page the matches returned on resolution, exactly as in Query.
 * The fields below decide what resolves the wait.
 */
USTRUCT(BlueprintType)
struct FWidgetFinderWaitRequest : public FWidgetFinderQueryRequest
{
	GENERATED_BODY()

	/**
	 * Tested against the RAW live match count, never the Limit/Offset page.
	 * GreaterOrEqual 1 waits for a widget to appear, Equal 0 for it to disappear.
	 */
	UPROPERTY(BlueprintReadWrite, Category = "WidgetFinder")
	EWidgetFinderQueryComparisonOperator Comparison = EWidgetFinderQueryComparisonOperator::GreaterOrEqual;

	/** The count the comparison tests against. */
	UPROPERTY(BlueprintReadWrite, Category = "WidgetFinder")
	int32 Threshold = 1;

	/** Resolve as a timeout after this many seconds. Negative waits indefinitely, 0 checks once. */
	UPROPERTY(BlueprintReadWrite, Category = "WidgetFinder")
	double TimeoutSeconds = 10.0;
};

/** Whether the call ran, why it failed, and how much it matched, so an agent can self-correct. */
USTRUCT(BlueprintType)
struct FWidgetFinderResponseBase
{
	GENERATED_BODY()

	/** False when the call could not run at all, such as on a syntax error. See ErrorMessage. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	bool bSuccess = true;

	/** Why the call failed when bSuccess is false, empty on success. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	FText ErrorMessage;

	/** Total matches before paging, so an under-constrained query is distinguishable from an exact one. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	int32 TotalMatchCount = 0;
};

/** Outcome of a Query call: the located widgets, plus the base's success and match counts. */
USTRUCT(BlueprintType)
struct FWidgetFinderQueryResponse : public FWidgetFinderResponseBase
{
	GENERATED_BODY()

	/** True when matches remain past this page, the tail having been dropped by Limit. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	bool bResultTruncated = false;

	/** The located widgets: the Offset/Limit page of the full match set. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	TArray<FWidgetFinderQueryMatch> Results;
};

/** Outcome of a WaitForQuery call: a query response, plus how the wait ended. */
USTRUCT(BlueprintType)
struct FWidgetFinderWaitResponse : public FWidgetFinderQueryResponse
{
	GENERATED_BODY()

	/** True when the count condition became satisfied. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	bool bConditionMet = false;

	/** True when the timeout elapsed first. Still a successful call, not an error. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	bool bTimedOut = false;
};

/** Inputs to Highlight. Only a query: every match is outlined, so there is no result cap. */
USTRUCT(BlueprintType)
struct FWidgetFinderHighlightRequest
{
	GENERATED_BODY()

	/** Widget Finder query, as Query takes (see GetQuerySyntax). Empty clears the highlight. */
	UPROPERTY(BlueprintReadWrite, Category = "WidgetFinder")
	FString Query;
};

/** Outcome of a Highlight call. The base's TotalMatchCount is the number of widgets outlined. */
USTRUCT(BlueprintType)
struct FWidgetFinderHighlightResponse : public FWidgetFinderResponseBase
{
	GENERATED_BODY()
};

/**
 * Service state, returned by StartService/StopService/GetServiceStatus. Start and stop are idempotent.
 * They report state rather than success, so read bRunning and WidgetCount to see what the call left behind.
 * A start refused during engine shutdown reports bRunning false.
 */
USTRUCT(BlueprintType)
struct FWidgetFinderServiceResponse
{
	GENERATED_BODY()

	/** True when the service is mirroring the live widget tree, so queries will work. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	bool bRunning = false;

	/** Storage backend holding the data (eg: TEDS, SQLite). Empty while stopped. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	FString Backend;

	/** Widgets currently stored. 0 while stopped, since stopping empties the store. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	int32 WidgetCount = 0;
};

/** One parameter of a query term returned by GetQuerySyntax. */
USTRUCT(BlueprintType)
struct FWidgetFinderQuerySyntaxParamInfo
{
	GENERATED_BODY()

	/** Parameter name (eg: value, x, step). */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	FString Name;

	/** What the parameter accepts, a literal or a nested node. See EWidgetFinderQueryParamType. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	EWidgetFinderQueryParamType Type = EWidgetFinderQueryParamType::String;

	/** What the parameter means. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	FString Description;

	/** The argument may be omitted, having a default. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	bool bOptional = false;

	/** Accepts one or more, comma-separated. Only ever the last parameter. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	bool bVariadic = false;

	/** The `*` match-any token is allowed here. False forces a concrete value. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	bool bAllowMatchAny = true;

	/** A `*` inside the value is allowed (Sav*, *Button). False means exact tokens only. String parameters only. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	bool bAllowPartialMatch = false;

	/** The constraint in words (eg: value should be 1 or more), which Signature states compactly. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	FString Rule;
};

/** One query term returned by GetQuerySyntax. */
USTRUCT(BlueprintType)
struct FWidgetFinderQuerySyntaxTermInfo
{
	GENERATED_BODY()

	/** Canonical name (eg: type, has, and). */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	FString Name;

	/** Accepted alternative names (eg: contains, descendant for has). */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	TArray<FString> Aliases;

	/** What the term matches. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	FString Description;

	/** Usage form. FWidgetFinderQuerySyntaxResponse::Description carries the token legend. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	FString Signature;

	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	TArray<FWidgetFinderQuerySyntaxParamInfo> Params;

	/** Terms an aggregate ORs its value across. Empty for every other term. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	TArray<FString> Members;

	/** True when a param is itself a sub-query or selector path. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	bool bTakesSubQuery = false;

	/** Fields this term reads, by name, which a request can ask a match to return. Empty for structural terms. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	TArray<FString> Fields;
};

/** One category of query terms returned by GetQuerySyntax. */
USTRUCT(BlueprintType)
struct FWidgetFinderQuerySyntaxCategoryInfo
{
	GENERATED_BODY()

	/** Which category this is. See EWidgetFinderQueryTermCategory. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	EWidgetFinderQueryTermCategory Category = EWidgetFinderQueryTermCategory::Value;

	/** Rules that apply to every term in this category. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	FString Description;

	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	TArray<FWidgetFinderQuerySyntaxTermInfo> Terms;
};

/** One field a match can return, listed by GetQuerySyntax. */
USTRUCT(BlueprintType)
struct FWidgetFinderQuerySyntaxFieldInfo
{
	GENERATED_BODY()

	/** Lowercase name to pass in a request's Fields, and the key it comes back under (eg: displaytext, abswidth). */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	FString Name;

	/** JSON type of the returned value. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	EWidgetFinderQueryFieldType Type = EWidgetFinderQueryFieldType::String;

	/** What the value holds. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	FString Description;
};

/** The complete query grammar, every term grouped by category, plus every field a match can return. */
USTRUCT(BlueprintType)
struct FWidgetFinderQuerySyntaxResponse
{
	GENERATED_BODY()

	/** Grammar overview plus the legend every per-term Signature is written in. Read this before the terms. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	FString Description;

	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	TArray<FWidgetFinderQuerySyntaxCategoryInfo> Categories;

	/** Every field a request's Fields can name, in registration order. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetFinder")
	TArray<FWidgetFinderQuerySyntaxFieldInfo> Fields;
};
