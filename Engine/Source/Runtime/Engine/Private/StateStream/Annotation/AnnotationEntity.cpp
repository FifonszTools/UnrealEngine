// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StateStream/Annotation/AnnotationEntity.h"
#include "ComponentRecreateRenderStateContext.h"
#include "HAL/IConsoleManager.h"
#include "StateStream/StateStreamGameInterface.h"
#include "StateStream/StateStreamTypes.h"
#include "StateStreamManager.h"
#include "StateStreamProducer.h"

REGISTER_ENTITY_STATE_STREAM(Annotation, UE::StateStream::Annotation::FAnnotationEntity, UE::StateStream::FGameProducerType)

static TAutoConsoleVariable<bool> CVarSceneAnnotations(
	TEXT("r.SceneAnnotations"),
	false,
	TEXT("Editor icons and other scene annotations are created as state stream annotation entities instead of legacy scene proxies.\n")
	TEXT("Read when render state is created, so changing it recreates all render state."),
	FConsoleVariableDelegate::CreateLambda([](IConsoleVariable* Variable)
	{
		FGlobalComponentRecreateRenderStateContext Context;
	}),
	ECVF_Default);

namespace UE::StateStream::Annotation
{
	bool IsEnabled()
	{
		return CVarSceneAnnotations.GetValueOnAnyThread();
	}
}
