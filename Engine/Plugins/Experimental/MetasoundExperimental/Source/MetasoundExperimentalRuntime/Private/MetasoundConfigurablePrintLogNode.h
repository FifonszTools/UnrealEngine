// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "CoreTypes.h"
#include "MetasoundDynamicInterfaceNodeConfiguration.h"
#include "MetasoundPrintLogNodeConfiguration.h"
#include "StructUtils/InstancedStruct.h"
#include "Templates/SharedPointer.h"

#include "MetasoundConfigurablePrintLogNode.generated.h"

namespace Metasound
{
	class IOperatorData;
}

// The same options as the standard Print Log's FMetaSoundPrintLogNodeConfiguration, beside the Type of the value it logs.
USTRUCT()
struct FMetaSoundConfigurablePrintLogNodeConfiguration : public FMetaSoundDynamicInterfaceNodeConfiguration
{
	GENERATED_BODY()

	/** The log verbosity the node writes with. */
	UPROPERTY(EditAnywhere, Category = General)
	EMetaSoundPrintLogSeverity Severity = EMetaSoundPrintLogSeverity::Display;

	/** The build configurations the node writes to the log in. Shipping builds only write to the log if their target enables logging in Shipping. */
	UPROPERTY(EditAnywhere, Category = General, meta = (Bitmask, BitmaskEnum = "/Script/MetasoundStandardNodes.EMetaSoundPrintLogBuilds"))
	int32 Builds = static_cast<int32>(EMetaSoundPrintLogBuilds::Debug | EMetaSoundPrintLogBuilds::Development);

PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS
	UE_EXPERIMENTAL_OVERRIDE(5.6, "Node operator data is still under development")
	virtual TSharedPtr<const Metasound::IOperatorData> GetOperatorData() const override;
PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS

#if WITH_DEV_AUTOMATION_TESTS
	virtual TArray<TInstancedStruct<FMetaSoundFrontendNodeConfiguration>> CreateTestConfigurations(const FMetasoundFrontendClass& InNodeClass) const override;
#endif // WITH_DEV_AUTOMATION_TESTS
};

#if WITH_EDITORONLY_DATA
namespace Metasound::Experimental::ConfigurablePrintLogNode
{
	// Registers the cook transform that removes Print Log nodes from cooked MetaSounds, except nodes set to Include in Cook.
	void RegisterCookTransforms();

	void UnregisterCookTransforms();
}
#endif // WITH_EDITORONLY_DATA
