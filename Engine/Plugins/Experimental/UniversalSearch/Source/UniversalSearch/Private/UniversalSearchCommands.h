// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Framework/Commands/Commands.h"

namespace UE::UniversalSearch
{
	/**
	 * Universal Search's commands. OpenSearch has no default key: the plugin's Config/EditorSettings.ini gives it Ctrl+P
	 * through [ProjectDefinedChords], taking it from Open Asset, so the swap only applies while the plugin is enabled.
	 */
	class FUniversalSearchCommands : public TCommands<FUniversalSearchCommands>
	{
	public:
		FUniversalSearchCommands();

		virtual void RegisterCommands() override;

		TSharedPtr<FUICommandInfo> OpenSearch;
	};
}
