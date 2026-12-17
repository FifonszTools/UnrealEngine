// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_VERSE_COMPILER || defined(__INTELLISENSE__)

#include "Containers/ArrayView.h"
#include "CoreTypes.h"
#include "Delegates/Delegate.h"

struct FAssetData;

namespace Verse::AssetReflection
{
// Broadcast on the game thread when asset manifest generation starts reflecting a set of assets. The view is valid until OnReflectionPassEnd.
SOLARIS_API TMulticastDelegate<void(TConstArrayView<FAssetData> Assets)>& OnReflectionPassBegin();

// Broadcast on the game thread when that reflection is done.
SOLARIS_API FSimpleMulticastDelegate& OnReflectionPassEnd();

// Broadcasts OnReflectionPassBegin when constructed and OnReflectionPassEnd when destroyed.
class FScopedReflectionPass
{
public:
	// Assets must outlive the pass.
	explicit FScopedReflectionPass(TConstArrayView<FAssetData> Assets)
	{
		OnReflectionPassBegin().Broadcast(Assets);
	}

	~FScopedReflectionPass()
	{
		OnReflectionPassEnd().Broadcast();
	}

	FScopedReflectionPass(const FScopedReflectionPass&) = delete;
	FScopedReflectionPass& operator=(const FScopedReflectionPass&) = delete;
};
} // namespace Verse::AssetReflection

#endif // WITH_VERSE_COMPILER || defined(__INTELLISENSE__)
