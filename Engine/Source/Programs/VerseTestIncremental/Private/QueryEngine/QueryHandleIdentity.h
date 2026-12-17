// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "QueryEngine/QueryHash.h"

#include "HAL/Platform.h"

// For the query engine only. A query or a host gets a handle from what holds it, and never makes its identity.

/** Identity of the Index'th handle of a query. Index 0 is the query's output. */
FQueryHash MakeHandleIdentity(const FQueryHash& QueryIdentity, uint32 Index);

/** Identity of the handle a query makes for Key, the hash of the key parts the query chose. */
FQueryHash MakeKeyedHandleIdentity(const FQueryHash& QueryIdentity, const FQueryHash& Key);

/**
 * Identity of the metadata of a handle: a second slot, which the handle's query fills in when it finalizes the handle.
 * It has its own content hash, so a query that reads only one of the two does not depend on the other.
 * It is the identity of the handle with one bit set, which no identity of a handle has.
 */
FQueryHash MakeMetadataIdentity(const FQueryHash& HandleIdentity);

bool IsMetadataIdentity(const FQueryHash& Identity);

/** Identity of the handle that Identity is, or is the metadata of. */
FQueryHash GetHandleIdentity(const FQueryHash& Identity);
