// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/VerseCodeModelCompiledProgram.h"
#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "VerseCodeModelLog.h"

DEFINE_LOG_CATEGORY(LogVerseCodeModel);

class FVerseCodeModelModule final : public IModuleInterface
{
public:
	virtual void ShutdownModule() override
	{
		UE::VerseCodeModel::FinishProgramDisposals();
	}
};

IMPLEMENT_MODULE(FVerseCodeModelModule, VerseCodeModel);
