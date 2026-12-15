// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/Backing.h"

#include "dna3/Introspect.h"

namespace dna3 {
namespace ext {

ExtensionDispatch::~ExtensionDispatch() = default;

Result ExtensionDispatch::declarations(UnitDeclarations* unitDeclarations) const {
    if (unitDeclarations == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    return introspect(unitDeclarations, nullptr);
}

}  // namespace ext
}  // namespace dna3
