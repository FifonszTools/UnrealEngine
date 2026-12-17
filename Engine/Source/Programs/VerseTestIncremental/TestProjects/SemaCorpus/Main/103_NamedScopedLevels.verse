# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# A `scoped{..}` level by name on a definition that is no data: a class, a function and a module, each written after the level. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

nsl_level := scoped{nsl_grantee}

nsl_definer<public> := module:
    nsl_class<nsl_level> := class:
        NslValue<public>:int = 1
    nsl_interface<nsl_level> := interface:
        NslGet<public>():int
    NslFunction<nsl_level>():int = 2
    nsl_inner<nsl_level> := module:
        NslInnerValue<public>:int = 3

    # Used from the module they are in
    NslOwn(X:nsl_class):int = X.NslValue + NslFunction() + nsl_inner.NslInnerValue

nsl_grantee<public> := module:
    nsl_impl := class(nsl_definer.nsl_interface):
        NslGet<override>():int = 4
    NslRead(X:nsl_definer.nsl_class):int = X.NslValue + nsl_definer.NslFunction() + nsl_definer.nsl_inner.NslInnerValue
