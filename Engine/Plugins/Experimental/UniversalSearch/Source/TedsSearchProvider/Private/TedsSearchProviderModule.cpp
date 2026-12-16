// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TedsSearchProviderModule.h"
#include "Modules/ModuleManager.h"

IMPLEMENT_MODULE(UE::UniversalSearch::TedsSearchProviders::FTedsSearchProviderModule, TedsSearchProvider);

namespace UE::UniversalSearch::TedsSearchProviders
{
	void FTedsSearchProviderModule::StartupModule()
	{

	}

	void FTedsSearchProviderModule::ShutdownModule()
	{

	}
}