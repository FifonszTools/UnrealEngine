// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/CoreMisc.h"
#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "Templates/UniquePtr.h"
#include "EditorFeatureRules.h"

class FEditorFeatureRulesModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		// The rules only change editor UI; commandlets have none.
		if (IsRunningCommandlet())
		{
			return;
		}

		// Once: the features are startup settings.
		Rules = MakeUnique<FEditorFeatureRules>();
		Rules->Update();
	}

	virtual void ShutdownModule() override
	{
		if (!Rules.IsValid())
		{
			return;
		}

		// At engine exit the modules the rules write to may already be gone.
		if (!IsEngineExitRequested())
		{
			Rules->UnapplyAll();
		}
		Rules.Reset();
	}

	const FEditorFeatureRules* GetRules() const
	{
		return Rules.Get();
	}

private:
	TUniquePtr<FEditorFeatureRules> Rules;
};

const FEditorFeatureRules* FEditorFeatureRules::GetModuleInstance()
{
	const FEditorFeatureRulesModule* Module = FModuleManager::GetModulePtr<FEditorFeatureRulesModule>(TEXT("EditorFeatureRules"));
	return Module ? Module->GetRules() : nullptr;
}

IMPLEMENT_MODULE(FEditorFeatureRulesModule, EditorFeatureRules);
