// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Dom/JsonValue.h"

// Forward declarations.
class UObject;
namespace Verse {
struct FRunningContext;
enum class EVisitState;
}

namespace UE::Verse
{

VERSENATIVE_API bool ObjectToJson(const UObject* ForObject, FString& OutJsonString);
VERSENATIVE_API TSharedPtr<FJsonObject> ObjectToJson(const UObject* ForObject, ::Verse::FRunningContext* Context = nullptr);

} // namespace UE::Verse
