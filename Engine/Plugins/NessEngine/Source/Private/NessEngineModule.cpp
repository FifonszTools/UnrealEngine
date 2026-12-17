// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "NessEngineLog.h"
#include "NessThreadCheck.h"
#include "NessUObjectBindingsInternal.h"
#include "NessUObjectRuntime.h"
#include "NiagaraTypes.h"
#include "UObject/UObjectGlobals.h"

DEFINE_LOG_CATEGORY(LogNessEngine);

namespace Ness::UE
{

////////////////////////////////////////////////////////////////////////////////

static void PreBindAllEngineTypes()
{
	{
		NESS_WRITE_LOCK(NessEngine_Pre);
		BindUObjectModuleOnce();
	}

	// FNiagaraTypeDefinitionHandle is saved and loaded via the type registry, which loads data enums.
	// Must happen after UUserDefinedEnum is bound, i.e. after static registrations are bound above.
	FNiagaraTypeDefinition::Init();
}

static FDelegateHandle GBindEngineHandle;
static void BindEngine(FName Name, ECompiledInUObjectsRegisteredStatus Status)
{
	if (Status == ECompiledInUObjectsRegisteredStatus::PreCDO)
	{
		UE_CALL_ONCE(PreBindAllEngineTypes); // Opens its own region, see above
	}
	else if (Status == ECompiledInUObjectsRegisteredStatus::PostCDO)
	{
		FCoreUObjectDelegates::CompiledInUObjectsRegisteredDelegate.Remove(GBindEngineHandle);
		GBindEngineHandle.Reset();
	}
}

} // namespace Ness::UE

////////////////////////////////////////////////////////////////////////////////

class FNessEngineModule final : public IModuleInterface
{
	virtual void StartupModule() override
	{
		FModuleManager::Get().LoadModuleChecked<IModuleInterface>(TEXT("NessUObject"));
		Ness::UE::GBindEngineHandle = FCoreUObjectDelegates::CompiledInUObjectsRegisteredDelegate.AddStatic(Ness::UE::BindEngine);
	}
};
IMPLEMENT_MODULE(FNessEngineModule, NessEngine);