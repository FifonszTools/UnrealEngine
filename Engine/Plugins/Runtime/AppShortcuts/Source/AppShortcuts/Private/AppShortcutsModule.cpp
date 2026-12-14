// Copyright Epic Games, Inc. All Rights Reserved.

#include "AppShortcutsPlatform.h"
#include "Modules/ModuleManager.h"

IMPLEMENT_MODULE(FDefaultModuleImpl, AppShortcuts);

DEFINE_LOG_CATEGORY(LogAppShortcuts);

namespace UE::AppShortcuts
{
	namespace Private
	{
		std::atomic<bool> GEventsAvailable { true };
	}

	void NotifyEventsAvailable()
	{
		Private::GEventsAvailable.store(true, std::memory_order_release);
	}

	bool ConsumeEventsAvailable()
	{
		return Private::GEventsAvailable.exchange(false, std::memory_order_acq_rel);
	}
}
