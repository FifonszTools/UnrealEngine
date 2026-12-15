// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseTestScriptCore.InterfaceWithNamedParams.gen.h"
#include "VerseTestScriptCore.InterfaceWithNamedParams.gen.ipp"
#include "VerseTestScriptCmd.InterfaceWithNamedParams.test_interface.gen.h"
#include "VerseTestScriptCmd.InterfaceWithNamedParams.test_interface.gen.ipp"
#include "VerseVM/VVMExecutionContext.h"

namespace verse {
TOptional<EVerseTrue> InterfaceWithNamedParams::CallWithABC(TInterfaceInstance<verse::test_interface> Interface,
                                                            int64 A,
                                                            int64 B,
                                                            TOptional<int64> const& C,
                                                            TOptional<int64> const& D)
{
    // Transact supplies a failure context for TestFunction because VNI module functions do not receive one.
    return FDecidesContext::Transact([&](FDecidesContext DecidesContext) {
        TIfNoRuntimeError<TOptional<EVerseTrue>> Result =
            Interface->TestFunction(verse::FExecutionContext::GetActiveContext(), DecidesContext, A, B, C, D);
        return Result ? *Result : TOptional<EVerseTrue>{};
    });
}
}
