// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/MaterialFunctionInterfaceEditorEvents.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialFunctionInterfaceEditorEvents)

#if WITH_EDITORONLY_DATA
bool FMaterialFunctionInterfaceEditorEvents::IsDependent(UMaterialFunctionInterface* OtherFunction)
{
	return OtherFunction == &GetOwner();
}
#endif // WITH_EDITORONLY_DATA
