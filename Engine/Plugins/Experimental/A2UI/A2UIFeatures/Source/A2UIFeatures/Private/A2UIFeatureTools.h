// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "IModelContextProtocolTool.h"
#include "Templates/SharedPointer.h"

namespace UE::A2UIFeatures
{

/** The MCP tools of features and spaces: a2ui_features, a2ui_feature, a2ui_publish_feature, a2ui_spaces, a2ui_space, a2ui_publish_space. */
TArray<TSharedRef<IModelContextProtocolTool>> MakeTools();

/** The line the MCP server's instructions get about features and spaces. */
FString GetInstructions();

}
