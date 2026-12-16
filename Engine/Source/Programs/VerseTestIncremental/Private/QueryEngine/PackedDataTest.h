// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"

class IQuerySession;

/** Packs values of types made for the test and reads them back. False if a check failed. OutLines is what to print. */
bool RunPackedDataTest(TArray<FString>& OutLines);

/** Runs queries whose results are packed through the session, and reads them. Begins the session, twice. */
bool RunPackedDataQueryTest(IQuerySession& Session, TArray<FString>& OutLines);
