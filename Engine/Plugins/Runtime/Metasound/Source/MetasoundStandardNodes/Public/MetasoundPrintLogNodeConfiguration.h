// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreTypes.h"
#include "MetasoundFrontendDocument.h"
#include "Misc/EnumClassFlags.h"
#include "Templates/SharedPointer.h"

#include "MetasoundPrintLogNodeConfiguration.generated.h"

#define UE_API METASOUNDSTANDARDNODES_API

namespace Metasound
{
	class IOperatorData;
}

/** The log verbosity a Print Log node writes with. */
UENUM()
enum class EMetaSoundPrintLogSeverity : uint8
{
	Verbose,
	Log,
	Display,
	Warning,
	Error
};

/** The build configurations a Print Log node writes to the log in. */
UENUM(meta = (Bitflags, UseEnumValuesAsMaskValuesInEditor = "true"))
enum class EMetaSoundPrintLogBuilds : uint8
{
	None = 0 UMETA(Hidden),
	Debug = 1 << 0,
	Development = 1 << 1,
	Test = 1 << 2,
	Shipping = 1 << 3
};
ENUM_CLASS_FLAGS(EMetaSoundPrintLogBuilds)

/** Print Log options, set per node in its details. */
USTRUCT()
struct FMetaSoundPrintLogNodeConfiguration : public FMetaSoundFrontendNodeConfiguration
{
	GENERATED_BODY()

	/** The log verbosity the node writes with. */
	UPROPERTY(EditAnywhere, Category = General)
	EMetaSoundPrintLogSeverity Severity = EMetaSoundPrintLogSeverity::Display;

	/** The build configurations the node writes to the log in. Shipping builds only write to the log if their target enables logging in Shipping. */
	UPROPERTY(EditAnywhere, Category = General, meta = (Bitmask, BitmaskEnum = "/Script/MetasoundStandardNodes.EMetaSoundPrintLogBuilds"))
	int32 Builds = static_cast<int32>(EMetaSoundPrintLogBuilds::Debug | EMetaSoundPrintLogBuilds::Development);

	UE_API virtual TSharedPtr<const Metasound::IOperatorData> GetOperatorData() const override;
};

#undef UE_API
