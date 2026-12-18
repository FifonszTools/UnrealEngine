// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"

namespace UE::A2UI
{

/** The text A2UI pastes: the system clipboard's, or the test clipboard's while one is in use. */
A2UISLATE_API FString PasteFromClipboard();

/** Puts text where PasteFromClipboard reads it. */
A2UISLATE_API void CopyToClipboard(const FString& Text);

/**
 * Swaps the system clipboard for an empty in-memory one until EndTestClipboard. Tests copy and paste through it
 * because a headless editor (-nullrhi, no display) has no system clipboard, and so a test does not overwrite the
 * user's clipboard. Calls do not nest.
 */
A2UISLATE_API void BeginTestClipboard();

A2UISLATE_API void EndTestClipboard();

/** Uses the test clipboard for its lifetime. */
class FA2UIScopedTestClipboard
{
public:
	FA2UIScopedTestClipboard()
	{
		BeginTestClipboard();
	}

	~FA2UIScopedTestClipboard()
	{
		EndTestClipboard();
	}

	FA2UIScopedTestClipboard(const FA2UIScopedTestClipboard&) = delete;
	FA2UIScopedTestClipboard& operator=(const FA2UIScopedTestClipboard&) = delete;
};

} // namespace UE::A2UI
