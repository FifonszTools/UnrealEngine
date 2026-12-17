// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"
#include "WidgetBlueprintAnalysisTypes.generated.h"

// TraceWidgetPropertyOverrides types

/** Where a traced property write came from: static origins (first seven) or the Blueprint-graph walk (last three). */
UENUM(BlueprintType)
enum class EWidgetPropertyAssignmentSource : uint8
{
	NativeClassDefault,
	GeneratedClassDefault,
	WidgetTreeArchetype,
	NamedSlotArchetype,
	VariantResolver,
	LegacyBinding,
	MVVMBinding,
	PreConstructSetter,
	ConstructSetter,
	RuntimeHandler,
};

/** Applied: guaranteed to run. DeclaredButUnconfirmed: might run (branch-gated write, enabled MVVM binding,
 *  variant candidate). KnownNotApplied: never runs (disabled MVVM binding). */
UENUM(BlueprintType)
enum class EWidgetPropertyApplicationStatus : uint8
{
	Applied,
	DeclaredButUnconfirmed,
	KnownNotApplied,
};

/** Discriminates the one Flags array's two possible row meanings. */
UENUM(BlueprintType)
enum class EWidgetPropertyOverrideFlagKind : uint8
{
	/** Guaranteed overwritten by a later, unconditional write to the same property. */
	Redundant,
	/** Whether this write or another wins cannot be statically determined. */
	Conflict,
};

/** One write location for one traced property; one Chains row. */
USTRUCT(BlueprintType, MinimalAPI)
struct FWidgetPropertyOverrideEntry
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	FName WidgetName;

	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	FString PropertyName;

	/** Position within this entry's own (WidgetName, PropertyName) chain. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	int32 Order = 0;

	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	EWidgetPropertyAssignmentSource Source = EWidgetPropertyAssignmentSource::NativeClassDefault;

	/** Which widget variable this write targets, and whether it's a VariableSet or a setter call. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	FString SourceDetail;

	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	FString ExportedValue;

	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	EWidgetPropertyApplicationStatus ApplicationStatus = EWidgetPropertyApplicationStatus::Applied;
};

/** The write TraceWidgetPropertyOverrides believes wins, one row per traced (widget, property) pair. */
USTRUCT(BlueprintType, MinimalAPI)
struct FWidgetPropertyWinner
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	FName WidgetName;

	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	FString PropertyName;

	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	EWidgetPropertyAssignmentSource WinningSource = EWidgetPropertyAssignmentSource::NativeClassDefault;

	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	FString WinningSourceDetail;

	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	FString EffectiveValue;

	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	FString Rationale;

	/** True only when this winner's own ApplicationStatus is Applied. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	bool bCertain = false;
};

/** One Redundant or Conflict observation about a traced property's write chain. */
USTRUCT(BlueprintType, MinimalAPI)
struct FWidgetPropertyOverrideFlag
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	EWidgetPropertyOverrideFlagKind Kind = EWidgetPropertyOverrideFlagKind::Redundant;

	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	FName WidgetName;

	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	FString PropertyName;

	/** The write location this flag is about, matching the entry's own SourceDetail. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	FString Location;

	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	FString ValueSet;

	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	FString Recommendation;
};

/** Return value of TraceWidgetPropertyOverrides. */
USTRUCT(BlueprintType, MinimalAPI)
struct FWidgetPropertyOverrideResult
{
	GENERATED_BODY()

	/** Keep alphabetically first: output keys are sorted, and this is the canary if the arrays get cut. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	int32 AvailablePropertyCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	TArray<FWidgetPropertyOverrideEntry> Chains;

	/** One row per distinct traced (widget, property) pair. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	TArray<FWidgetPropertyWinner> Winners;

	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	TArray<FWidgetPropertyOverrideFlag> Flags;
};

// GetWidgetConnectionMap / GetViewModelConnectionMap types

/** Which of the four connection mechanisms a row describes. */
UENUM(BlueprintType)
enum class EWidgetConnectionKind : uint8
{
	VMFieldBinding,
	EventBinding,
	Delegate,
	LegacyPropertyBinding,
};

/** Misconfigured only applies to VMFieldBinding rows, the only kind with a checkable type. Every
 *  other kind stays binary: Connected or Unconnected. */
UENUM(BlueprintType)
enum class EWidgetConnectionStatus : uint8
{
	Connected,
	Unconnected,
	Misconfigured,
};

/** Populated only when Status == Misconfigured. */
UENUM(BlueprintType)
enum class EWidgetConnectionFixability : uint8
{
	Fixable,
	Unbridgeable,
	Unknown,
};

/** One row of a widget's or ViewModel's connection map: a binding, event, or delegate. */
USTRUCT(BlueprintType, MinimalAPI)
struct FWidgetConnectionEntry
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	EWidgetConnectionKind Kind = EWidgetConnectionKind::VMFieldBinding;

	/** Only meaningful for EventBinding rows ("mvvm" vs "blueprint_bind"). Empty otherwise. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	FString KindDetail;

	/** The bound field/event/delegate's own name. For VMFieldBinding rows, the ViewModel's source field. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	FString ConnectionName;

	/** Populated for VMFieldBinding rows only. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	FString ViewModel;

	/** The widget this connection is declared or found on. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	FString Widget;

	/** Set instead of Widget when a VMFieldBinding targets a class member variable rather than a
	 *  widget-tree property. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	FString TargetVariable;

	/** A graph name, "MVVM View", "Blueprint Bindings", or the scope searched if nothing was found. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	FString DeclaredIn;

	/** What an EventBinding or Delegate row runs: an MVVM event's destination path ("ViewModel.Function" or
	 *  "Widget.Function"), otherwise the bound event node's title or the custom event a dispatcher's Add Delegate
	 *  node points at. Empty for the other kinds and when no handler is found. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	FString Handler;

	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	EWidgetConnectionStatus Status = EWidgetConnectionStatus::Connected;

	/** Populated only when Status == Misconfigured. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	FString Fix;

	/** Populated only when Status == Misconfigured. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	EWidgetConnectionFixability Fixability = EWidgetConnectionFixability::Unknown;
};

/** Return value of GetWidgetConnectionMap. */
USTRUCT(BlueprintType, MinimalAPI)
struct FWidgetConnectionMapResult
{
	GENERATED_BODY()

	/** Total rows matching ScopeFilter. Keep alphabetically first: output keys are sorted, and this is
	 *  the canary if Connections gets cut. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	int32 AvailableConnectionCount = 0;

	/** Unconnected/Misconfigured rows first. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	TArray<FWidgetConnectionEntry> Connections;

	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	int32 ConnectedCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	int32 UnconnectedCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	int32 MisconfiguredCount = 0;
};

/** One Widget Blueprint's own connections to the queried ViewModel, narrowed to just its
 *  VMFieldBinding rows for that ViewModel. */
USTRUCT(BlueprintType, MinimalAPI)
struct FViewModelWidgetConnections
{
	GENERATED_BODY()

	/** The widget's own soft object path, not a display name. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	FString WidgetPath;

	/** Unconnected/Misconfigured rows first. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	TArray<FWidgetConnectionEntry> Connections;

	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	int32 ConnectedCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	int32 UnconnectedCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	int32 MisconfiguredCount = 0;
};

/** Return value of GetViewModelConnectionMap. */
USTRUCT(BlueprintType, MinimalAPI)
struct FViewModelConnectionMapResult
{
	GENERATED_BODY()

	/** Sum of every referencing widget's own Connections.Num(). Keep alphabetically first: output keys
	 *  are sorted, and this is the canary if Widgets gets cut. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	int32 AvailableConnectionCount = 0;

	/** Count of referencing Widget Blueprints found. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	int32 AvailableWidgetCount = 0;

	/** Grouped per widget, not one flat list. */
	UPROPERTY(BlueprintReadOnly, Category = "WidgetStaticAnalysis")
	TArray<FViewModelWidgetConnections> Widgets;
};
