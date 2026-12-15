// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

namespace UE::AssetPathLibrary::Private
{
	/**
	 * Makes the AICallable functions of UAssetPathLibrary tools of the toolset registry until UnregisterToolset, from now
	 * or from when the engine is initialized, whichever comes last.
	 */
	void RegisterToolset();

	void UnregisterToolset();

	/** Whether the toolset registry holds UAssetPathLibrary */
	bool IsToolsetRegistered();
}
