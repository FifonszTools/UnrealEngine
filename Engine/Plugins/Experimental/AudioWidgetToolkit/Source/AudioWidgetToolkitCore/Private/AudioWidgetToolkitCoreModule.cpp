// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AudioWidgetToolkitCoreModule.h"

#include "Modules/ModuleManager.h"
#include "Rack/AudioToolkitAnalyzerRackBuiltInUnits.h"
#include "Rack/AudioToolkitAnalyzerRackUnitRegistry.h"
#include "Utils/AudioToolkitCoreStyle.h"

namespace UE::Audio::WidgetToolkit
{
	void FAudioWidgetToolkitCoreModule::StartupModule()
	{
		using namespace AnalyzerRackBuiltInUnits;

		CoreStyle::Register();

		// In the order of the rack's default layout, top to bottom.
		FAudioToolkitAnalyzerRackUnitType RackUnitTypes[] = { MakeLoudnessUnitType(), MakeMeterUnitType(), MakeVectorscopeUnitType() };

		for (FAudioToolkitAnalyzerRackUnitType& RackUnitType : RackUnitTypes)
		{
			const FAudioToolkitAnalyzerRackUnitTypeHandle RackUnitTypeHandle = FAudioToolkitAnalyzerRackUnitRegistry::Get().RegisterUnitType(MoveTemp(RackUnitType));

			if (RackUnitTypeHandle.IsValid())
			{
				RackUnitTypeHandles.Add(RackUnitTypeHandle);
			}
		}
	}

	void FAudioWidgetToolkitCoreModule::ShutdownModule()
	{
		for (const FAudioToolkitAnalyzerRackUnitTypeHandle RackUnitTypeHandle : RackUnitTypeHandles)
		{
			FAudioToolkitAnalyzerRackUnitRegistry::Get().UnregisterUnitType(RackUnitTypeHandle);
		}

		RackUnitTypeHandles.Reset();

		CoreStyle::Unregister();
	}
}

IMPLEMENT_MODULE(UE::Audio::WidgetToolkit::FAudioWidgetToolkitCoreModule, AudioWidgetToolkitCore)
