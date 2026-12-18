// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/**
 * Checks with ids: what a case, a fixture and a recorder report through instead of raising automation errors themselves,
 * so a control can run the same code with a mechanism switched off and require exactly the named checks to fail.
 */
namespace UE::NetPhysics::Tests
{

class INetPhysChecks
{
public:
	virtual ~INetPhysChecks() = default;

	/** Reports one check. Returns bCondition, so a caller can stop where going on makes no sense. */
	virtual bool Check(const TCHAR* Id, bool bCondition, const FString& Message) = 0;
};

/** An order-dependent hash of the rows a case recorded: two runs of a repeatable case log the same value. */
class FNetPhysRecorderHash
{
public:
	NETPHYSICSTESTKIT_API void Add(int32 Value);
	NETPHYSICSTESTKIT_API void Add(double Value);
	NETPHYSICSTESTKIT_API void Add(FStringView Value);

	uint64 GetValue() const
	{
		return Value;
	}

	int32 GetNumRows() const
	{
		return NumRows;
	}

private:
	void AddBytes(const void* Data, int32 NumBytes);

	uint64 Value = 0;
	int32 NumRows = 0;
};

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
