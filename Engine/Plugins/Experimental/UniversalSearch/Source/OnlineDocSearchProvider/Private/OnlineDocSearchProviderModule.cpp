// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "OnlineDocSearchProviderModule.h"
#include "Modules/ModuleManager.h"

IMPLEMENT_MODULE(UE::UniversalSearch::OnlineDocSearchProvider::FOnlineDocSearchProviderModule, OnlineDocSearchProvider);

namespace UE::UniversalSearch::OnlineDocSearchProvider
{
	void FOnlineDocSearchProviderModule::StartupModule()
	{
	}

	void FOnlineDocSearchProviderModule::ShutdownModule()
	{
	}
}