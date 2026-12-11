// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "AnimNextFunctionReference.h"
#include "BindableValue/UAFBindableTypes.h"
#include "BindableValue/UAFPropertyBinding.h"
#include "Containers/UnrealString.h"
#include "Engine/DataAsset.h"
#include "UAF/AnimOpCore/UAFAnimOp.h"
#include "UObject/Object.h"

#include "BindableValueFunctionTests.generated.h"

// A function input that owns memory, so passing it by copying its bytes would be wrong.
USTRUCT()
struct FUAFBindableArgumentTestStruct
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Test")
	FString Text;

	UPROPERTY(EditAnywhere, Category = "Test")
	int32 Number = 0;
};

// The layout FUAFPropertyBinding had before its function reference became an FUAFFunctionCall.
USTRUCT(meta = (Hidden))
struct FUAFLegacyFunctionBindingTestStruct
{
	GENERATED_BODY()

	UPROPERTY()
	FAnimNextFunctionReference SourceFunction;

	UPROPERTY()
	EUAFBindingSourceType SourceType = EUAFBindingSourceType::Variable;
};

// An object holding one bindable, so a details panel can edit it for several objects at once.
UCLASS()
class UUAFBindableFunctionTestObject : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "Test")
	FBindableInt32 Value;
};

namespace UE::UAF
{
	// The output of the leaf node the Timeline native binding tests update. The tests don't evaluate it.
	USTRUCT()
	struct FUAFNativeBindingTestSourceAnimOp : public FUAFAnimOp
	{
		GENERATED_BODY()
		UAF_DECLARE_ANIMOP(FUAFNativeBindingTestSourceAnimOp)

		FUAFNativeBindingTestSourceAnimOp()
			: FUAFAnimOp(0, 1)
		{
			InitializeAs<FUAFNativeBindingTestSourceAnimOp>();
		}
	};
}

// A struct a data asset field holds, so a native binding can read a member of a field.
USTRUCT()
struct FUAFNativeBindingTestSettings
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Test")
	float Weight = 0.0f;

	UPROPERTY(EditAnywhere, Category = "Test")
	FVector Direction = FVector::ZeroVector;

#if WITH_EDITORONLY_DATA
	// Missing from cooked data, so a binding can't read it.
	UPROPERTY(EditAnywhere, Category = "Test")
	float EditorOnlyWeight = 0.0f;
#endif
};

// An object holding one float bindable, so a details panel can show a native binding on it.
UCLASS()
class UUAFNativeBindingTestObject : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "Test")
	FBindableFloat Value;
};

// An enum a data asset field holds.
UENUM()
enum class EUAFNativeBindingTestMode : uint8
{
	First,
	Second,
	Third,
};

// A data asset whose fields the Data Asset Property native function reads.
UCLASS()
class UUAFNativeBindingTestDataAsset : public UDataAsset
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "Test")
	float Speed = 0.0f;

	UPROPERTY(EditAnywhere, Category = "Test")
	int32 Count = 0;

	UPROPERTY(EditAnywhere, Category = "Test")
	bool bEnabled = false;

	UPROPERTY(EditAnywhere, Category = "Test")
	FVector Offset = FVector::ZeroVector;

	UPROPERTY(EditAnywhere, Category = "Test")
	FUAFNativeBindingTestSettings Settings;

	UPROPERTY(EditAnywhere, Category = "Test")
	FName Label;

	UPROPERTY(EditAnywhere, Category = "Test")
	int64 BigCount = 0;

	UPROPERTY(EditAnywhere, Category = "Test")
	uint8 SmallCount = 0;

	UPROPERTY(EditAnywhere, Category = "Test")
	FQuat Rotation = FQuat::Identity;

	UPROPERTY(EditAnywhere, Category = "Test")
	FTransform Pose = FTransform::Identity;

	UPROPERTY(EditAnywhere, Category = "Test")
	EUAFNativeBindingTestMode Mode = EUAFNativeBindingTestMode::First;

	// Another asset, so a binding can read a property through it.
	UPROPERTY(EditAnywhere, Category = "Test")
	TObjectPtr<UObject> Other;

	// Another asset of this class, so a member path can step through an object to its properties.
	UPROPERTY(EditAnywhere, Category = "Test")
	TObjectPtr<UUAFNativeBindingTestDataAsset> Next;

	UPROPERTY(EditAnywhere, Category = "Test")
	TArray<float> Weights;

	// Not editable, so the editor doesn't offer it.
	UPROPERTY()
	float Internal = 0.0f;

#if WITH_EDITORONLY_DATA
	// Missing from cooked data, so the editor doesn't offer it.
	UPROPERTY(EditAnywhere, Category = "Test")
	float EditorOnlySpeed = 0.0f;
#endif
};

// A subclass, whose assets have the properties the data asset class declares.
UCLASS()
class UUAFNativeBindingDerivedTestDataAsset : public UUAFNativeBindingTestDataAsset
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "Test")
	float DerivedSpeed = 0.0f;
};

// A data asset of an unrelated class with a property of the same name, which a field of the other class doesn't read.
UCLASS()
class UUAFNativeBindingOtherTestDataAsset : public UDataAsset
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "Test")
	float Speed = 0.0f;
};
