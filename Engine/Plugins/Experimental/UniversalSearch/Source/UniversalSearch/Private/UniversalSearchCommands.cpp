// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "UniversalSearchCommands.h"

#include "Styling/AppStyle.h"

#define LOCTEXT_NAMESPACE "UniversalSearchCommands"

namespace UE::UniversalSearch
{
	FUniversalSearchCommands::FUniversalSearchCommands()
		: TCommands<FUniversalSearchCommands>(
			TEXT("UniversalSearch"),
			LOCTEXT("ContextName", "Universal Search"),
			NAME_None,
			FAppStyle::GetAppStyleSetName())
	{
	}

	void FUniversalSearchCommands::RegisterCommands()
	{
		UI_COMMAND(OpenSearch, "Universal Search", "Opens or closes Universal Search.", EUserInterfaceActionType::Button, FInputChord());
	}
}

#undef LOCTEXT_NAMESPACE
