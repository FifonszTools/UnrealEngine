// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// NessUObject internals currently shared with NessEngine and VerseNess.
//
// Only meant for temporary workarounds and API exploration, not intended for shipping use.
// Everything here is expected to be replaced by a proper public API or made private.
// Module-private declarations belong in Private headers, not here.

#include "NessTypes.h"

#define UE_API NESSUOBJECT_API

namespace Ness { struct ILeafRangeBinding; }
namespace Ness::UE
{

UE_INTERNAL UE_API const ILeafRangeBinding& GetVerseStringLeafBinding();
UE_INTERNAL UE_API void BindUObjectModuleOnce();

} // namespace Ness::UE

#undef UE_API
