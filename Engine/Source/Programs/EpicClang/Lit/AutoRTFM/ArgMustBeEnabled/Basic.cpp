// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// RUN: clang++ -fautortfm -fno-exceptions %linux_x64_options -fsyntax-only -Xclang -verify %s
// RUN: clang++ -fautortfm -fno-exceptions %linux_aarch64_options -fsyntax-only -Xclang -verify %s

#include "AutoRTFM/Defines.h"

#define ARG_MUST_BE_ENABLED [[clang::autortfm_arg_must_be_enabled]]
#define ARG_MUST_BE_ENABLED_IF(Cond) [[clang::autortfm_arg_must_be_enabled(Cond)]]

AUTORTFM_ENABLE void EnabledFn() {}
AUTORTFM_OPEN void OpenFn() {}
AUTORTFM_DISABLE void DisabledFn() {} // #DisabledFn

AUTORTFM_INFER void InferEnabledFn() { EnabledFn(); }
AUTORTFM_INFER void InferDisabledFn() { DisabledFn(); } // #InferDisabledFn

struct FTarget
{
    AUTORTFM_ENABLE void EnabledMethod() {}
    AUTORTFM_OPEN void OpenMethod() {}
    AUTORTFM_DISABLE void DisabledMethod() {} // #DisabledMethod
    AUTORTFM_INFER void InferEnabledMethod() { EnabledFn(); }
    AUTORTFM_INFER void InferDisabledMethod() { DisabledFn(); } // #InferDisabledMethod

    AUTORTFM_OVERRIDE_MAY_DISABLE virtual void VirtualMethod() {}
};

struct FDerivedEnabled : FTarget
{
    AUTORTFM_ENABLE void VirtualMethod() override {}
};

void RegisterStatic(ARG_MUST_BE_ENABLED void (*Fn)()); // expected-note 4 {{parameter requiring an AutoRTFM-enabled callable declared here}}

template <bool bSafe>
void RegisterStaticCond(ARG_MUST_BE_ENABLED_IF(bSafe) void (*Fn)()); // expected-note {{parameter requiring an AutoRTFM-enabled callable declared here}}

template <typename Class>
void RegisterMethod(Class* Obj, ARG_MUST_BE_ENABLED void (Class::*Method)()); // expected-note 3 {{parameter requiring an AutoRTFM-enabled callable declared here}}

template <typename FunctorType>
void RegisterLambda(ARG_MUST_BE_ENABLED FunctorType&& F); // expected-note 2 {{parameter requiring an AutoRTFM-enabled callable declared here}}

// Also test forwarding a verified parameter through a wrapper (e.g. AddRaw -> CreateRaw).
void ForwardStatic(ARG_MUST_BE_ENABLED void (*Fn)())
{
    RegisterStatic(Fn);
}

void TestAccepted(FTarget* T, FDerivedEnabled* D)
{
    RegisterStatic(&EnabledFn);
    RegisterStatic(EnabledFn);
    RegisterStatic(&OpenFn);
    RegisterStatic(&InferEnabledFn);
    ForwardStatic(&EnabledFn);

    RegisterStaticCond<true>(&EnabledFn);
    RegisterStaticCond<false>(&DisabledFn);
    RegisterStaticCond<false>(nullptr);

    RegisterMethod(T, &FTarget::EnabledMethod);
    RegisterMethod(T, &FTarget::OpenMethod);
    RegisterMethod(T, &FTarget::InferEnabledMethod);
    RegisterMethod(T, &FTarget::VirtualMethod);
    RegisterMethod(D, &FDerivedEnabled::VirtualMethod);

    RegisterLambda([] AUTORTFM_ENABLE {});
    RegisterLambda([] AUTORTFM_OPEN {});
    RegisterLambda([]() {});
}

void TestRejected(FTarget* T, void (*OpaqueFn)(), void (FTarget::*OpaqueMethod)())
{
    // Direct disabled function pointer
    RegisterStatic(&DisabledFn); // expected-error {{cannot pass AutoRTFM-disabled function 'DisabledFn' to parameter requiring an AutoRTFM-enabled callable}}
    // expected-note@-1 {{to fix, either mark the target function AUTORTFM_ENABLE}}
    // expected-note@-2 {{see Engine/Source/Runtime/AutoRTFM/Documentation/ModesAndAttributes.md}}
    // expected-note@#DisabledFn {{declaration of AutoRTFM-disabled function 'DisabledFn' here}}
    // expected-note@#DisabledFn {{AUTORTFM_DISABLE declared here}}

    // Inferred-to-disable function pointer
    RegisterStatic(&InferDisabledFn); // expected-error {{cannot pass AutoRTFM-disabled function 'InferDisabledFn' to parameter requiring an AutoRTFM-enabled callable}}
    // expected-note@-1 {{to fix, either mark the target function AUTORTFM_ENABLE}}
    // expected-note@-2 {{see Engine/Source/Runtime/AutoRTFM/Documentation/ModesAndAttributes.md}}
    // expected-note@#InferDisabledFn {{declaration of AutoRTFM-disabled function 'InferDisabledFn' here}}
    // expected-note@#InferDisabledFn {{AUTORTFM_INFER declared here}}

    // Conditional attribute evaluates to true
    RegisterStaticCond<true>(&DisabledFn); // expected-error {{cannot pass AutoRTFM-disabled function 'DisabledFn' to parameter requiring an AutoRTFM-enabled callable}}
    // expected-note@-1 {{to fix, either mark the target function AUTORTFM_ENABLE}}
    // expected-note@-2 {{see Engine/Source/Runtime/AutoRTFM/Documentation/ModesAndAttributes.md}}
    // expected-note@#DisabledFn {{declaration of AutoRTFM-disabled function 'DisabledFn' here}}
    // expected-note@#DisabledFn {{AUTORTFM_DISABLE declared here}}

    // Null pointer
    RegisterStatic(nullptr); // expected-error {{null function pointer cannot be passed to parameter requiring an AutoRTFM-enabled callable}}

    // Indirect / opaque function pointer variable
    RegisterStatic(OpaqueFn); // expected-error {{cannot verify AutoRTFM mode of indirect function pointer passed to parameter requiring an AutoRTFM-enabled callable}}
    // expected-note@-1 {{to fix, either mark the target function AUTORTFM_ENABLE}}

    // Direct disabled member function pointer
    RegisterMethod(T, &FTarget::DisabledMethod); // expected-error {{cannot pass AutoRTFM-disabled function 'DisabledMethod' to parameter requiring an AutoRTFM-enabled callable}}
    // expected-note@-1 {{to fix, either mark the target function AUTORTFM_ENABLE}}
    // expected-note@-2 {{see Engine/Source/Runtime/AutoRTFM/Documentation/ModesAndAttributes.md}}
    // expected-note@#DisabledMethod {{declaration of AutoRTFM-disabled function 'DisabledMethod' here}}
    // expected-note@#DisabledMethod {{AUTORTFM_DISABLE declared here}}

    // Inferred-to-disable member function pointer
    RegisterMethod(T, &FTarget::InferDisabledMethod); // expected-error {{cannot pass AutoRTFM-disabled function 'InferDisabledMethod' to parameter requiring an AutoRTFM-enabled callable}}
    // expected-note@-1 {{to fix, either mark the target function AUTORTFM_ENABLE}}
    // expected-note@-2 {{see Engine/Source/Runtime/AutoRTFM/Documentation/ModesAndAttributes.md}}
    // expected-note@#InferDisabledMethod {{declaration of AutoRTFM-disabled function 'InferDisabledMethod' here}}
    // expected-note@#InferDisabledMethod {{AUTORTFM_INFER declared here}}

    // Opaque member function pointer
    RegisterMethod(T, OpaqueMethod); // expected-error {{cannot verify AutoRTFM mode of indirect function pointer passed to parameter requiring an AutoRTFM-enabled callable}}
    // expected-note@-1 {{to fix, either mark the target function AUTORTFM_ENABLE}}

    // Disabled lambda
    RegisterLambda([] AUTORTFM_DISABLE {}); // expected-error {{cannot pass AutoRTFM-disabled lambda 'operator()' to parameter requiring an AutoRTFM-enabled callable}}
    // expected-note@-1 {{declaration of AutoRTFM-disabled lambda 'operator()' here}}
    // expected-note@-2 {{AUTORTFM_DISABLE declared here}}
    // expected-note@-3 {{to fix, either mark the target function AUTORTFM_ENABLE}}
    // expected-note@-4 {{see Engine/Source/Runtime/AutoRTFM/Documentation/ModesAndAttributes.md}}

    // Function pointer passed to generic lambda-taking parameter
    RegisterLambda(OpaqueFn); // expected-error {{cannot verify AutoRTFM mode of indirect function pointer passed to parameter requiring an AutoRTFM-enabled callable}}
    // expected-note@-1 {{to fix, either mark the target function AUTORTFM_ENABLE}}
}
