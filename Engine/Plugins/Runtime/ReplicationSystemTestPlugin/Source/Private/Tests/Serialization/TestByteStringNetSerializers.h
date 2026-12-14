// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/AnsiString.h"
#include "Containers/Array.h"
#include "Containers/Utf8String.h"
#include "Misc/Optional.h"
#include "UObject/ObjectMacros.h"
#include "VerseVM/VVMNativeString.h"
#include "Tests/ReplicationSystem/ReplicatedTestObject.h"
#include "TestByteStringNetSerializers.generated.h"

USTRUCT()
struct FTestByteStringNetSerializers_Struct
{
	GENERATED_BODY()

	UPROPERTY(Transient)
	FVerseString String;

	UPROPERTY(Transient)
	TOptional<FVerseString> OptionalString;

	UPROPERTY(Transient)
	FUtf8String Utf8String;

	UPROPERTY(Transient)
	FAnsiString AnsiString;
};

UCLASS()
class UTestByteStringNetSerializers_TestObject : public UReplicatedTestObject
{
	GENERATED_BODY()
public:
	UTestByteStringNetSerializers_TestObject();

	void RegisterReplicationFragments(UE::Net::FFragmentRegistrationContext& Fragments, UE::Net::EFragmentRegistrationFlags RegistrationFlags) override;

	UPROPERTY(Transient, Replicated)
	FVerseString String;

	UPROPERTY(Transient, Replicated)
	TArray<FVerseString> StringArray;

	UPROPERTY(Transient, Replicated)
	FUtf8String Utf8String;

	UPROPERTY(Transient, Replicated)
	FAnsiString AnsiString;

	UPROPERTY(Transient, Replicated)
	FTestByteStringNetSerializers_Struct Struct;

	UPROPERTY(Transient, Replicated)
	int32 Counter = 0;
};
