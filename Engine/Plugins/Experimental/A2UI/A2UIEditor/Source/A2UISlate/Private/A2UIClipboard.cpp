// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "A2UIClipboard.h"

#include "HAL/PlatformApplicationMisc.h"
#include "Misc/AssertionMacros.h"
#include "Misc/Optional.h"

namespace UE::A2UI
{

namespace Private
{

static TOptional<FString> TestClipboard;

} // namespace Private

FString PasteFromClipboard()
{
	if (Private::TestClipboard.IsSet())
	{
		return Private::TestClipboard.GetValue();
	}

	FString Text;
	FPlatformApplicationMisc::ClipboardPaste(Text);
	return Text;
}

void CopyToClipboard(const FString& Text)
{
	if (Private::TestClipboard.IsSet())
	{
		Private::TestClipboard = Text;
		return;
	}

	FPlatformApplicationMisc::ClipboardCopy(*Text);
}

void BeginTestClipboard()
{
	// Not check: Python reaches this, and a script that raised before ending its test clipboard must not crash the editor.
	ensure(!Private::TestClipboard.IsSet());
	Private::TestClipboard.Emplace();
}

void EndTestClipboard()
{
	Private::TestClipboard.Reset();
}

} // namespace UE::A2UI
