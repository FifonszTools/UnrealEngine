// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "Templates/UniquePtr.h"
#include "ToolsetCore/ToolsetRegistration.h"
#include "VerseCodeModelTools.h"

class FVerseCodeModelToolsetModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		Registration = MakeUnique<UE::Toolset::FToolsetRegistration>(UVerseCodeModelTools::StaticClass());
	}

	virtual void ShutdownModule() override
	{
		Registration.Reset();
	}

private:
	TUniquePtr<UE::Toolset::FToolsetRegistration> Registration;
};

IMPLEMENT_MODULE(FVerseCodeModelToolsetModule, VerseCodeModelToolset)
