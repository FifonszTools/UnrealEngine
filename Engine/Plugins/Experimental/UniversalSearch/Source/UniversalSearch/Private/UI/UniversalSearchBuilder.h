// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

namespace UE::UniversalSearch::UI
{
	/** Adds a Search button after every editor's main menu, which opens the search palette. */
	class SUniversalSearchBuilder
	{
	public:
		void Initialize();
		void Shutdown();
	};
} // namespace UE::UniversalSearch::UI
