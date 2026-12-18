// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseCodeModelSubsystem.h"

#include "Compiler/VerseCodeModelCompiler.h"
#include "Engine/Engine.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"
#include "VerseCodeModel.h"
#include "VerseRuntimeValue.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(VerseCodeModelSubsystem)

UVerseCodeModelSubsystem* UVerseCodeModelSubsystem::Get()
{
	UVerseCodeModelSubsystem* Subsystem = GEngine != nullptr ? GEngine->GetEngineSubsystem<UVerseCodeModelSubsystem>() : nullptr;

	// Subsystems deinitialize in no set order and stay reachable until all have: one that deinitializes after
	// this one must not be handed a subsystem whose model is gone.
	return Subsystem != nullptr && Subsystem->CodeModel.IsValid() ? Subsystem : nullptr;
}

const FVerseCodeModel& UVerseCodeModelSubsystem::GetCodeModel() const
{
	check(CodeModel.IsValid());
	return *CodeModel;
}

FVerseCodeModel& UVerseCodeModelSubsystem::GetMutableCodeModel()
{
	return const_cast<FVerseCodeModel&>(AsConst(*this).GetCodeModel());
}

void UVerseCodeModelSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);

	CodeModel = MakeUnique<FVerseCodeModel>(FVerseCodeModelCompiler::MakeEditor());
	ProgramChangedHandle = CodeModel->Event().OnProgramChanged().AddStatic(&UE::VerseCodeModelVM::ForgetGeneratedTypes);
}

void UVerseCodeModelSubsystem::Deinitialize()
{
	CodeModel->Event().OnProgramChanged().Remove(ProgramChangedHandle);
	ProgramChangedHandle.Reset();
	CodeModel.Reset();

	Super::Deinitialize();
}
