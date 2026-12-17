// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "BackgroundHandoff.h"
#include "HAL/IConsoleManager.h"
#include "IoStoreBackgroundHandoffLog.h"
#include "Misc/CoreDelegates.h"
#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"

DEFINE_LOG_CATEGORY(LogIoStoreBackgroundHandoff);

namespace UE::IoStore::BackgroundHandoff
{

class FIoStoreBackgroundHandoffModule final
	: public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		Handoff = MakeShared<FBackgroundHandoff>();

		// Restore only after the engine is up: it may claim background downloads
		FCoreDelegates::GetOnPostEngineInit().AddRaw(this, &FIoStoreBackgroundHandoffModule::OnPostEngineInit);

#if PLATFORM_IOS
		// iOS also deactivates for Control Center, notifications and calls while the game stays visible, and its main thread waits for
		// that broadcast. Background downloads can still be created after entering the background, which runs in a background task.
		DeactivateHandle = FCoreDelegates::ApplicationWillEnterBackgroundDelegate.AddSP(Handoff.ToSharedRef(), &FBackgroundHandoff::OnWillDeactivate);
#else
		// Android only lets the download worker start its foreground service while the application is still in the foreground
		DeactivateHandle = FCoreDelegates::ApplicationWillDeactivateDelegate.AddSP(Handoff.ToSharedRef(), &FBackgroundHandoff::OnWillDeactivate);
#endif
		ReactivateHandle = FCoreDelegates::ApplicationHasReactivatedDelegate.AddSP(Handoff.ToSharedRef(), &FBackgroundHandoff::OnHasReactivated);

#if !UE_BUILD_SHIPPING
		SimulateCommand = IConsoleManager::Get().RegisterConsoleCommand(
			TEXT("iax.BackgroundHandoff.Simulate"),
			TEXT("Runs the hand-over as if the application left ('Deactivate') or returned to ('Reactivate') the foreground."),
			FConsoleCommandWithArgsDelegate::CreateRaw(this, &FIoStoreBackgroundHandoffModule::OnSimulateCommand),
			ECVF_Cheat);
#endif
	}

	virtual void ShutdownModule() override
	{
#if !UE_BUILD_SHIPPING
		if (SimulateCommand != nullptr)
		{
			IConsoleManager::Get().UnregisterConsoleObject(SimulateCommand);
			SimulateCommand = nullptr;
		}
#endif

		FCoreDelegates::GetOnPostEngineInit().RemoveAll(this);
#if PLATFORM_IOS
		FCoreDelegates::ApplicationWillEnterBackgroundDelegate.Remove(DeactivateHandle);
#else
		FCoreDelegates::ApplicationWillDeactivateDelegate.Remove(DeactivateHandle);
#endif
		FCoreDelegates::ApplicationHasReactivatedDelegate.Remove(ReactivateHandle);

		if (Handoff.IsValid())
		{
			Handoff->Stop();
			Handoff.Reset();
		}
	}

private:
	void OnPostEngineInit()
	{
		FCoreDelegates::GetOnPostEngineInit().RemoveAll(this);
		Handoff->Start();
	}

#if !UE_BUILD_SHIPPING
	void OnSimulateCommand(const TArray<FString>& Args)
	{
		if (Args.Num() == 1 && Args[0] == TEXT("Deactivate"))
		{
			Handoff->OnWillDeactivate();
		}
		else if (Args.Num() == 1 && Args[0] == TEXT("Reactivate"))
		{
			Handoff->OnHasReactivated();
		}
		else
		{
			UE_LOGF(LogIoStoreBackgroundHandoff, Display, "Usage: iax.BackgroundHandoff.Simulate Deactivate|Reactivate");
		}
	}

	IConsoleObject* SimulateCommand = nullptr;
#endif

	TSharedPtr<FBackgroundHandoff>	Handoff;
	FDelegateHandle					DeactivateHandle;
	FDelegateHandle					ReactivateHandle;
};

} // namespace UE::IoStore::BackgroundHandoff

IMPLEMENT_MODULE(UE::IoStore::BackgroundHandoff::FIoStoreBackgroundHandoffModule, IoStoreBackgroundHandoff);
