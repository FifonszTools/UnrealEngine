// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Delegates/IDelegateInstance.h"
#include "Subsystems/EngineSubsystem.h"
#include "Templates/UniquePtr.h"
#include "VerseCodeModel.h"

#include "VerseCodeModelSubsystem.generated.h"

#define UE_API VERSECODEMODEL_API

/**
 * Integrates the Verse code model in the editor: owns the editor's FVerseCodeModel and ties it to the editor's other systems.
 * An engine subsystem and not an editor one: the editor executable run with -game compiles Verse from source as the editor
 * does, and has no editor subsystems.
 */
UCLASS(MinimalAPI)
class UVerseCodeModelSubsystem : public UEngineSubsystem
{
	GENERATED_BODY()

public:
	/** The code model subsystem. Null where the engine has none, and whenever it holds no code model: before it initializes and once it deinitializes. */
	UE_API static UVerseCodeModelSubsystem* Get();

	/** The editor's code model, there for as long as Get() hands out this subsystem. */
	UE_API const FVerseCodeModel& GetCodeModel() const;

	/** GetCodeModel, for what edits the model or subscribes to its events. */
	UE_API FVerseCodeModel& GetMutableCodeModel();

	UE_API virtual void Initialize(FSubsystemCollectionBase& Collection) override;

	UE_API virtual void Deinitialize() override;

private:
	TUniquePtr<FVerseCodeModel> CodeModel;

	FDelegateHandle ProgramChangedHandle;
};

#undef UE_API
