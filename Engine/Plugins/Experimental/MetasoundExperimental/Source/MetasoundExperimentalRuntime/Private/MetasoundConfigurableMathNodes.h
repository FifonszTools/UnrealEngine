// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "MetasoundDynamicInterfaceNodeConfiguration.h"
#include "MetasoundFrontendDocument.h"
#include "StructUtils/InstancedStruct.h"

#include "MetasoundConfigurableMathNodes.generated.h"

// Configurable replacements for the per-type math nodes in MetasoundStandardNodes' MetasoundMathNodes.cpp. Each
// operator has its own configuration struct.
//
// Every operator takes a primary operand and a sub-interface of additional operands, applied in order. The class
// interface declares both, so FMetaSoundDynamicInterfaceNodeConfiguration builds each node's interface:
// SubInterfaceCounts["Operands"] is the number of additional operands, and VariantSelections holds the operand
// pairing as "DataType" (primary operand and Out) and "OperandDataType" (additional operands). The first operand
// instance keeps the AdditionalOperands vertex name and later ones are numbered (AdditionalOperands_1, ...), so a
// node saved with one operand loads unchanged.

// Configures Add operand types as one pairing, since the primary operand and additional operand can be different types.
USTRUCT()
struct FMetaSoundAddNodeConfiguration : public FMetaSoundDynamicInterfaceNodeConfiguration
{
	GENERATED_BODY()

PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS
private:
	UE_EXPERIMENTAL_OVERRIDE(6.0, "Node configuration data type API is still under development")
	virtual bool ResolveVertexDataType(const FMetasoundFrontendClass& InClass, const FMetasoundFrontendNode& InNode,
		FName InVertexName, Metasound::EVertexDirection InDirection, FName InDataType,
		FMetaSoundFrontendVertexDataTypeResolution& OutResolution) const override;

	UE_EXPERIMENTAL_OVERRIDE(6.0, "Node configuration data type API is still under development")
	virtual bool ApplyVertexDataType(const FMetasoundFrontendClass& InClass, const FMetasoundFrontendNode& InNode,
		FName InVertexName, Metasound::EVertexDirection InDirection, const FMetaSoundFrontendVertexDataTypeResolution& InResolution) override;
public:
PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS

#if WITH_DEV_AUTOMATION_TESTS
	virtual TArray<TInstancedStruct<FMetaSoundFrontendNodeConfiguration>> CreateTestConfigurations(const FMetasoundFrontendClass& InNodeClass) const override;
#endif // WITH_DEV_AUTOMATION_TESTS
};

// Configures Subtract operand types as one pairing, since both operands and Out share one type.
USTRUCT()
struct FMetaSoundSubtractNodeConfiguration : public FMetaSoundDynamicInterfaceNodeConfiguration
{
	GENERATED_BODY()

PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS
private:
	UE_EXPERIMENTAL_OVERRIDE(6.0, "Node configuration data type API is still under development")
	virtual bool ResolveVertexDataType(const FMetasoundFrontendClass& InClass, const FMetasoundFrontendNode& InNode,
		FName InVertexName, Metasound::EVertexDirection InDirection, FName InDataType,
		FMetaSoundFrontendVertexDataTypeResolution& OutResolution) const override;

	UE_EXPERIMENTAL_OVERRIDE(6.0, "Node configuration data type API is still under development")
	virtual bool ApplyVertexDataType(const FMetasoundFrontendClass& InClass, const FMetasoundFrontendNode& InNode,
		FName InVertexName, Metasound::EVertexDirection InDirection, const FMetaSoundFrontendVertexDataTypeResolution& InResolution) override;
public:
PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS

#if WITH_DEV_AUTOMATION_TESTS
	virtual TArray<TInstancedStruct<FMetaSoundFrontendNodeConfiguration>> CreateTestConfigurations(const FMetasoundFrontendClass& InNodeClass) const override;
#endif // WITH_DEV_AUTOMATION_TESTS
};

// Configures Multiply operand types as one pairing, since the primary operand and additional operand can be different types.
USTRUCT()
struct FMetaSoundMultiplyNodeConfiguration : public FMetaSoundDynamicInterfaceNodeConfiguration
{
	GENERATED_BODY()

PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS
private:
	UE_EXPERIMENTAL_OVERRIDE(6.0, "Node configuration data type API is still under development")
	virtual bool ResolveVertexDataType(const FMetasoundFrontendClass& InClass, const FMetasoundFrontendNode& InNode,
		FName InVertexName, Metasound::EVertexDirection InDirection, FName InDataType,
		FMetaSoundFrontendVertexDataTypeResolution& OutResolution) const override;

	UE_EXPERIMENTAL_OVERRIDE(6.0, "Node configuration data type API is still under development")
	virtual bool ApplyVertexDataType(const FMetasoundFrontendClass& InClass, const FMetasoundFrontendNode& InNode,
		FName InVertexName, Metasound::EVertexDirection InDirection, const FMetaSoundFrontendVertexDataTypeResolution& InResolution) override;
public:
PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS

#if WITH_DEV_AUTOMATION_TESTS
	virtual TArray<TInstancedStruct<FMetaSoundFrontendNodeConfiguration>> CreateTestConfigurations(const FMetasoundFrontendClass& InNodeClass) const override;
#endif // WITH_DEV_AUTOMATION_TESTS
};

// Configures Divide operand types as one pairing, since the primary operand and additional operand can be different types.
USTRUCT()
struct FMetaSoundDivideNodeConfiguration : public FMetaSoundDynamicInterfaceNodeConfiguration
{
	GENERATED_BODY()

PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS
private:
	UE_EXPERIMENTAL_OVERRIDE(6.0, "Node configuration data type API is still under development")
	virtual bool ResolveVertexDataType(const FMetasoundFrontendClass& InClass, const FMetasoundFrontendNode& InNode,
		FName InVertexName, Metasound::EVertexDirection InDirection, FName InDataType,
		FMetaSoundFrontendVertexDataTypeResolution& OutResolution) const override;

	UE_EXPERIMENTAL_OVERRIDE(6.0, "Node configuration data type API is still under development")
	virtual bool ApplyVertexDataType(const FMetasoundFrontendClass& InClass, const FMetasoundFrontendNode& InNode,
		FName InVertexName, Metasound::EVertexDirection InDirection, const FMetaSoundFrontendVertexDataTypeResolution& InResolution) override;
public:
PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS

#if WITH_DEV_AUTOMATION_TESTS
	virtual TArray<TInstancedStruct<FMetaSoundFrontendNodeConfiguration>> CreateTestConfigurations(const FMetasoundFrontendClass& InNodeClass) const override;
#endif // WITH_DEV_AUTOMATION_TESTS
};
