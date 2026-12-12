// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#if WITH_EDITORONLY_DATA
#include "IO/IoHash.h"
#include "Templates/TypeCompatibleBytes.h"

#define UE_API RENDERASSETS_API

namespace UE::DerivedData
{

struct FCacheKey;

namespace Private
{
	struct FCacheKeyDummy
	{
		const ANSICHAR* BucketNamePtrDummy = nullptr;
		FIoHash HashDummy;
	};
} // Private

struct FCacheKeyProxy : private TAlignedBytes<sizeof(UE::DerivedData::Private::FCacheKeyDummy), alignof(UE::DerivedData::Private::FCacheKeyDummy)>
{
	/** Constructs a proxy holding an empty cache key (null bucket, zero hash). */
	UE_API FCacheKeyProxy();
	UE_API FCacheKeyProxy(const FCacheKey& InKey);
	UE_API ~FCacheKeyProxy();
	FCacheKey* AsCacheKey() { return (FCacheKey*)this;  }
	const FCacheKey* AsCacheKey() const { return (const FCacheKey*)this; }
};

} // UE::DerivedData

#undef UE_API

#endif // WITH_EDITORONLY_DATA
