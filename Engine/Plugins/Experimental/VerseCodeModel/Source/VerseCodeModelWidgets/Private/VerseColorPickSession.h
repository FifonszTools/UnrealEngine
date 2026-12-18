// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Math/Color.h"
#include "Misc/Optional.h"
#include "VerseColorPicker.h"

namespace UE::VerseCodeModelWidgets::Private
{

/** What one open colour picker has picked so far, and what its caller is told as it goes and when it closes. */
class FVerseColorPickSession
{
public:
	explicit FVerseColorPickSession(const FVerseColorPickerArgs& InArgs);

	void HandlePicked(FLinearColor Color);
	void HandleCancelled();
	void HandleClosed();

private:
	FLinearColor InitialColor;
	FOnVerseColorPreviewed OnPreviewed;
	FOnVerseColorCommitted OnCommitted;
	FSimpleDelegate OnClosed;

	TOptional<FLinearColor> PickedColor;
	bool bIsCancelled = false;
};

}
