// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseColorPicker.h"

#include "VerseColorPickSession.h"
#include "Widgets/Colors/SColorPicker.h"
#include "Widgets/SWindow.h"

namespace UE::VerseCodeModelWidgets::Private
{

FVerseColorPickSession::FVerseColorPickSession(const FVerseColorPickerArgs& InArgs)
	: InitialColor(InArgs.InitialColor)
	, OnPreviewed(InArgs.OnPreviewed)
	, OnCommitted(InArgs.OnCommitted)
	, OnClosed(InArgs.OnClosed)
{
}

void FVerseColorPickSession::HandlePicked(FLinearColor Color)
{
	PickedColor = Color;
	OnPreviewed.ExecuteIfBound(Color);
}

void FVerseColorPickSession::HandleCancelled()
{
	bIsCancelled = true;
}

void FVerseColorPickSession::HandleClosed()
{
	if (!bIsCancelled && PickedColor.IsSet() && *PickedColor != InitialColor)
	{
		OnCommitted.ExecuteIfBound(*PickedColor);
	}
	else if (PickedColor.IsSet())
	{
		OnPreviewed.ExecuteIfBound(TOptional<FLinearColor>());
	}
	OnClosed.ExecuteIfBound();
}

}

void FVerseColorPicker::Open(const FVerseColorPickerArgs& Args)
{
	using namespace UE::VerseCodeModelWidgets::Private;

	// Owned by the picker's delegates alone, so it lasts exactly as long as the picker.
	const TSharedRef<FVerseColorPickSession> Session = MakeShared<FVerseColorPickSession>(Args);

	FColorPickerArgs PickerArgs;
	PickerArgs.bUseAlpha = Args.bUseAlpha;
	PickerArgs.InitialColor = Args.InitialColor;
	PickerArgs.ParentWidget = Args.ParentWidget;
	PickerArgs.OnColorCommitted = FOnLinearColorValueChanged::CreateLambda([Session](FLinearColor Color)
		{
			Session->HandlePicked(Color);
		});
	PickerArgs.OnColorPickerCancelled = FOnColorPickerCancelled::CreateLambda([Session](FLinearColor OriginalColor)
		{
			Session->HandleCancelled();
		});
	PickerArgs.OnColorPickerWindowClosed = FOnWindowClosed::CreateLambda([Session](const TSharedRef<SWindow>& Window)
		{
			Session->HandleClosed();
		});
	OpenColorPicker(PickerArgs);
}
