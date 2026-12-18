// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Modules/ModuleInterface.h"
#include "Rack/AudioToolkitAnalyzerRackUnitRegistry.h"

namespace UE::Audio::WidgetToolkit
{
	class FAudioWidgetToolkitCoreModule final : public IModuleInterface
	{
	public:
		virtual void StartupModule() override;
		virtual void ShutdownModule() override;

	private:
		// The analyzer rack unit types registered at startup, to unregister at shutdown.
		TArray<FAudioToolkitAnalyzerRackUnitTypeHandle> RackUnitTypeHandles;
	};
}
