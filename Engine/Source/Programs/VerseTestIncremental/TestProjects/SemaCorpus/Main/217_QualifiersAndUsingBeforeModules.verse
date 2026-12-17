# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Modules, `using` and qualifiers written before the modules and classes they name.

DqmOuter<public> := module:
    using{DqmInner}
    using{DqmSide}
    DqmUse<public>():int = DqmDeep() + DqmSideValue
    dqm_holder<public> := class(dqm_deep_base):
        (dqm_holder:)DqmOwn<public>:int = 0
        (dqm_deep_base:)DqmShared<override>:int = 2
        DqmRead<public>((local:)DqmOwn:int):int = (local:)DqmOwn + (dqm_holder:)DqmOwn + (dqm_deep_base:)DqmShared
    DqmInner<public> := module:
        DqmDeep<public>():int = 1
        dqm_deep_base<public> := class:
            DqmShared<public>:int = 1
    DqmSide<public> := module:
        DqmSideValue<public>:int = 4

# Names with the module as their qualifier, and through the path, before the module of the path is written
using{DqmLate}
DqmFromLate<public>():int = (DqmLate:)DqmLateValue + DqmLate.DqmIn() + (/incremental.test/SemaCorpus/Main/DqmLate:)DqmIn()
DqmLate<public> := module:
    (DqmLate:)DqmLateValue<public>:int = 5
    DqmIn<public>():int = (DqmLate:)DqmIn2()
    (DqmLate:)DqmIn2<public>():int = 6

dqm_calls():int =
    DqmOuter.DqmUse() + DqmOuter.dqm_holder{}.DqmRead(1) + DqmFromLate()
