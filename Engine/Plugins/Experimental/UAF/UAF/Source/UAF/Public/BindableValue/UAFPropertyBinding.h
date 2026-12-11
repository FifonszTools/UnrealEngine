// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "BindableValue/UAFFunctionCall.h"
#include "BindableValue/UAFNativeFunction.h"
#include "BindableValue/UAFObjectFieldReference.h"
#include "PropertyBindingPath.h"
#include "Variables/AnimNextVariableReference.h"

#include "UAFPropertyBinding.generated.h"

/**
 * Describes how to source a bound property value.
 */
UENUM()
enum class EUAFBindingSourceType : uint8
{
	/** Direct UAF variable (top-level, with type-match or type-promotion). */
	Variable,

	/** A dot-separated path into a struct-type UAF variable. */
	SubProperty,

	/** A RigVM function whose return value is used. */
	Function,

	/** A registered native function whose return value, or a member of it, is used. */
	Native,
};

/**
 * Describes the source side of a property binding: where to read a value from at runtime.
 * The target is implicit — determined by which FBindableXxx member holds this struct.
 */
USTRUCT()
struct FUAFPropertyBinding
{
	GENERATED_BODY()

	/**
	 * The UAF variable to read from.
	 * Used when SourceType is Variable or SubProperty.
	 */
	UPROPERTY(EditAnywhere, Category = "Binding")
	FAnimNextVariableReference SourceVariable;

	/**
	 * Dot-separated path to the leaf property.
	 * Used when SourceType is SubProperty, into the struct variable, or Native, into the function's return value when it isn't empty.
	 */
	UPROPERTY(EditAnywhere, Category = "Binding")
	FPropertyBindingPath SubPropertyPath;

	/**
	 * The RigVM function whose return value is used, and the values for its inputs.
	 * Used only when SourceType is Function.
	 */
	UPROPERTY(EditAnywhere, Category = "Binding")
	FUAFFunctionCall FunctionCall;

	/**
	 * The native function whose return value is used, and the values for its inputs.
	 * Used only when SourceType is Native.
	 */
	UPROPERTY(EditAnywhere, Category = "Binding")
	FUAFNativeCall NativeCall;

	/**
	 * The properties SubPropertyPath names in the native function's return value, one for each segment, resolved from the type the call
	 * returns. Used only when SourceType is Native. The editor writes it whenever it writes SubPropertyPath.
	 * TODO: Consolidate with FUAFPropertyBinding::SubPropertyPath (and SubProperty bindings) later, so there is one resolved path.
	 */
	UPROPERTY(EditAnywhere, Category = "Binding")
	TArray<FUAFObjectFieldReference> NativeMemberPath;

	/** How to source the bound value. */
	UPROPERTY(EditAnywhere, Category = "Binding")
	EUAFBindingSourceType SourceType = EUAFBindingSourceType::Variable;

#if WITH_EDITORONLY_DATA
	UPROPERTY(meta = (SkipBindingTraversal))
	FAnimNextFunctionReference SourceFunction_DEPRECATED;

	void PostSerialize(const FArchive& Ar);

	// Imports with deprecated properties included, so text saved before FunctionCall existed still loads its function.
	bool ImportTextItem(const TCHAR*& Buffer, int32 PortFlags, UObject* Parent, FOutputDevice* ErrorText);
#endif

#if WITH_EDITOR
	bool operator==(const FUAFPropertyBinding& Other) const
	{
		if  (SourceType == Other.SourceType)
		{
			switch (SourceType)
			{
			case EUAFBindingSourceType::Variable:
				return SourceVariable == Other.SourceVariable;
			case EUAFBindingSourceType::SubProperty:
				return SourceVariable == Other.SourceVariable && SubPropertyPath == Other.SubPropertyPath;
			case EUAFBindingSourceType::Function:
				return FunctionCall == Other.FunctionCall;
			case EUAFBindingSourceType::Native:
				return NativeCall == Other.NativeCall && SubPropertyPath == Other.SubPropertyPath;
			}
		}
	
		return false;
	}

	// Human-readable label for the source: the function's debug name,
	// or the native function's id or variable name with any sub-property path appended.
	FString GetSourceLabel() const
	{
		if (SourceType == EUAFBindingSourceType::Function)
		{
			return FunctionCall.GetDebugName();
		}

		FString Label = SourceType == EUAFBindingSourceType::Native ? UE::UAF::GetNativeCallLabel(NativeCall.GetFunctionId())
			: SourceVariable.GetName().ToString();
		if (SubPropertyPath.NumSegments() > 0)
		{
			Label += TEXT(".") + SubPropertyPath.ToString();
		}

		return Label;
	}

	// The object owning this binding's source: the function's or variable/sub-property's asset, or null.
	const UObject* GetSourceObject() const
	{
		switch (SourceType)
		{
		case EUAFBindingSourceType::Function:
			{
				return FunctionCall.GetObject().Get();
			}
		case EUAFBindingSourceType::Variable:
		case EUAFBindingSourceType::SubProperty:
			{
				return SourceVariable.GetObject().Get();
			}
		case EUAFBindingSourceType::Native:
			{
				// A native function is code, not an asset.
				return nullptr;
			}
		}
		
		return nullptr;
	}
#endif

private:
#if WITH_EDITORONLY_DATA
	void UpgradeDeprecatedFunction();
#endif
};

#if WITH_EDITORONLY_DATA
template<>
struct TStructOpsTypeTraits<FUAFPropertyBinding> : public TStructOpsTypeTraitsBase2<FUAFPropertyBinding>
{
	enum
	{
		WithPostSerialize = true,
		WithImportTextItem = true,
	};
};
#endif
