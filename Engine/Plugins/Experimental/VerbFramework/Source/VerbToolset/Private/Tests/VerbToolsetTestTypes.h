// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "IVerbParticipant.h"
#include "UObject/Object.h"
#include "VerbFilter.h"
#include "VerbMessages/VerbMessageBase.h"

#include "VerbToolsetTestTypes.generated.h"

/** Test message for the VerbToolset automation tests. */
USTRUCT()
struct FVerbToolsetTestMessage : public FVerbMessageBase
{
	GENERATED_BODY()

	/** Count the test filter compares against MinCount. */
	UPROPERTY()
	int32 Count = 0;

	/** Tag the test filter compares against RequiredTag. */
	UPROPERTY()
	FName Tag;

	/** Any object, to exercise object fields. */
	UPROPERTY()
	TObjectPtr<UObject> Target = nullptr;

	virtual FString ToString() const override
	{
		return FString::Printf(TEXT("VerbToolsetTestMessage Count=%d Tag=%s"), Count, *Tag.ToString());
	}
};

/** Child of the test message, to test type matching. */
USTRUCT()
struct FVerbToolsetTestChildMessage : public FVerbToolsetTestMessage
{
	GENERATED_BODY()
};

/** Opts into message resolution and resolves to nothing, so no native listener may receive it. */
USTRUCT()
struct FVerbToolsetTestResolverMessage : public FVerbToolsetTestMessage
{
	GENERATED_BODY()

	virtual bool WithVerbMessageResolver() const override { return true; }
	virtual TInstancedStruct<FVerbMessageBase> ResolveVerbMessage() const override { return {}; }
};

/** Resolves into a test message with the same Count, and counts how often its resolver runs. */
USTRUCT()
struct FVerbToolsetTestCountingResolverMessage : public FVerbToolsetTestMessage
{
	GENERATED_BODY()

	static inline int32 NumResolves = 0;

	virtual bool WithVerbMessageResolver() const override { return true; }
	virtual TInstancedStruct<FVerbMessageBase> ResolveVerbMessage() const override
	{
		++NumResolves;
		FVerbToolsetTestMessage Resolved;
		Resolved.Count = Count;
		// Explicit type: without it, the variadic Make overload would build the base struct from this argument.
		return TInstancedStruct<FVerbMessageBase>::Make<FVerbToolsetTestMessage>(Resolved);
	}
};

/** Does not support native listeners and has no resolver, so it never reaches a native filter. */
USTRUCT()
struct FVerbToolsetTestNoNativeMessage : public FVerbToolsetTestMessage
{
	GENERATED_BODY()

	virtual bool SupportNativeListeners() const override { return false; }
};

/** Passes a test message whose Count is at least MinCount and, when RequiredTag is set, whose Tag matches. Delta = Count. */
USTRUCT()
struct FVerbToolsetTestFilter : public FVerbFilter
{
	GENERATED_BODY()

	/** Smallest Count that passes. */
	UPROPERTY()
	int32 MinCount = 0;

	/** Tag a message must carry; None accepts any tag. */
	UPROPERTY()
	FName RequiredTag;

	virtual bool Evaluate(const TConstStructView<FVerbMessageBase>& MessageData) const override;
	virtual double GetDelta(const TConstStructView<FVerbMessageBase>& MessageData) const override;
};

/** Redirects itself to Target as a verb participant and author. */
UCLASS()
class UVerbToolsetTestRedirector : public UObject, public IVerbParticipant
{
	GENERATED_BODY()

public:
	UPROPERTY()
	TObjectPtr<UObject> Target = nullptr;

	virtual UObject* GetVerbParticipant() const override { return Target; }
};

/** A plain object with no player behind it. */
UCLASS()
class UVerbToolsetTestParticipant : public UObject
{
	GENERATED_BODY()
};
