// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/UnrealString.h"
#include "CoreGlobals.h"
#include "IDeviceProfileSelectorModule.h"
#include "Logging/LogMacros.h"
#include "Misc/CommandLine.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Parse.h"
#include "Modules/ModuleManager.h"

DEFINE_LOG_CATEGORY_STATIC(LogWasmDeviceProfileSelector, Log, All);

/** The web page picks the profile from the browser and passes it as -WebBrowserProfile=; without a page it is "Wasm" */
class FWasmDeviceProfileSelectorModule : public IDeviceProfileSelectorModule
{
public:
	virtual const FString GetRuntimeDeviceProfileName() override
	{
		FString ProfileName;
		// FParse::Value skips spaces after the '=', so an empty value would read the next argument; only a configured profile counts
		if (!FParse::Value(FCommandLine::Get(), TEXT("WebBrowserProfile="), ProfileName) || ProfileName.IsEmpty()
			|| !GConfig->DoesSectionExist(*(ProfileName + TEXT(" DeviceProfile")), GDeviceProfilesIni))
		{
			ProfileName = TEXT("Wasm");
		}
		UE_LOGF(LogWasmDeviceProfileSelector, Display, "Selected device profile: %ls", *ProfileName);
		return ProfileName;
	}
};

IMPLEMENT_MODULE(FWasmDeviceProfileSelectorModule, WasmDeviceProfileSelector);
