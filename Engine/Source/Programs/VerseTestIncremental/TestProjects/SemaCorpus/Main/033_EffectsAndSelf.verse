# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The effects of expressions in the default of a member, and a member named in the default of another: a `final` data member of the same class or interface, read with the effect `dictates` unless it is `predicts`, and a `final` `var`, read through its pointer with the effect `reads`. A name the class overrides is the override. No valid default names `Self`: the legacy compiler does not implement it there. Every fact, identifier line and `expr` line `semacompare Main` lists of this file is expected to be `same`.

EfsData:int = 4
efs_enum := enum{EfsA, EfsB}

# A `final` member named in the default of a member written after it
efs_class := class:
    EfsFinal<final>:int = 1
    EfsRead:int = EfsFinal
    EfsQualified:int = (efs_class:)EfsFinal
    EfsLogic<final>:logic = true
    EfsLogicRead:logic = EfsLogic
    EfsTuple<final>:tuple(int, logic) = (1, true)
    EfsTupleRead:tuple(int, logic) = EfsTuple
    EfsPair:tuple(int, int) = (EfsFinal, EfsFinal)
    EfsAny:any = EfsFinal
    EfsComparable:comparable = EfsLogic
    EfsFinalChain<final>:int = EfsFinal
    EfsChainRead:int = EfsFinalChain
    EfsEnum<final>:efs_enum = efs_enum.EfsA
    EfsEnumRead:efs_enum = EfsEnum
    EfsOption<final>:?int = false
    EfsOptionRead:?int = EfsOption
    EfsType<final>:type = int
    EfsTypeRead:type = EfsType
    EfsBlock:int = block{EfsFinal}
    EfsPrivate<private><final>:int = 5
    EfsPrivateRead<public>:int = EfsPrivate
    EfsProtected<protected><final>:int = 6
    EfsProtectedRead<public>:int = EfsProtected

    # Data of the module has no effect
    EfsModuleData:int = EfsData

    # A `predicts` member is read with no effect
    EfsPredicts<final><predicts>:int = 1
    EfsPredictsRead:int = EfsPredicts

    # A `var` is read through its pointer
    var EfsVar<final>:int = 2
    EfsVarRead:int = EfsVar
    EfsQualifiedVar:int = (efs_class:)EfsVar
    var EfsVarFromVar:int = EfsVar
    var EfsVarFromFinal:int = EfsFinal
    EfsVarTuple:tuple(int, int) = (EfsVar, EfsFinal)
    EfsVarAny:any = EfsVar
    var EfsVarTupleVar<final>:tuple(int, int) = (1, 2)
    EfsVarTupleRead:tuple(int, int) = EfsVarTupleVar
    var<private> EfsPrivateVar<final>:int = 3
    EfsPrivateVarRead:int = EfsPrivateVar
    var<protected> EfsProtectedVar<final>:int = 3
    EfsProtectedVarRead:int = EfsProtectedVar
    var<internal> EfsInternalVar<final>:int = 3
    EfsInternalVarRead:int = EfsInternalVar
    var<scoped{/incremental.test/SemaCorpus/Main}> EfsScopedVar<final>:int = 3
    EfsScopedVarRead:int = EfsScopedVar

# The effects of the class's constructor are the allowed effects of its members' defaults
efs_computes := class<computes>:
    EfsCFinal<final>:int = 1
    EfsCRead:int = EfsCFinal
    EfsCData:int = EfsData

efs_transacts := class<transacts>:
    EfsTFinal<final>:int = 1
    EfsTRead:int = EfsTFinal
    var EfsTVar<final>:int = 2
    EfsTVarRead:int = EfsTVar

efs_final_class := class<final>:
    EfsFFinal<final>:int = 1
    EfsFRead:int = EfsFFinal

efs_abstract := class<abstract>:
    EfsAFinal<final>:int = 1
    EfsARead:int = EfsAFinal
    EfsANoDefault:int

efs_unique := class<unique>:
    EfsUFinal<final>:int = 1
    EfsURead:int = EfsUFinal

efs_concrete := class<concrete>:
    EfsNFinal<final>:int = 1
    EfsNRead:int = EfsNFinal
    EfsNType:type = efs_concrete

efs_interface := interface:
    EfsIFinal<final>:int = 1
    EfsIRead:int = EfsIFinal
    EfsIData:int = EfsData
    var EfsIVar<final>:int = 1
    EfsIVarRead:int = EfsIVar

efs_implements := class(efs_interface):
    EfsMFinal<final>:int = 1
    EfsMRead:int = EfsMFinal

# A name the class overrides: the override, with or without the class of the first definition as its qualifier
efs_base := class:
    EfsMethod():int = 1
    EfsOverridden:int = 1
    EfsBaseFinal<final>:int = 2
    EfsBaseRead:int = EfsBaseFinal

efs_sub := class(efs_base):
    EfsMethod<override>():int = 2
    EfsOverridden<override><final>:int = 3
    EfsSubRead:int = EfsOverridden
    EfsSubQualified:int = (efs_base:)EfsOverridden
    EfsSubOwn<final>:int = 4
    EfsSubOwnRead:int = EfsSubOwn
    EfsSubOwnQualified:int = (efs_sub:)EfsSubOwn
    EfsSubType:type = efs_sub
    EfsSubOption:?efs_sub = false
    EfsSubBaseType:type = efs_base

efs_concrete_sub := class<concrete>(efs_base):
    EfsOverridden<override><final>:int = 3
    EfsConcreteRead:int = EfsOverridden
    EfsConcreteQualified:int = (efs_base:)EfsOverridden
    EfsConcreteType:type = efs_concrete_sub

# The class of a parametric type
efs_parametric(t:type) := class:
    EfsPFinal<final>:int = 1
    EfsPRead:int = EfsPFinal
    EfsPOption<final>:?t = false
    EfsPOptionRead:?t = EfsPOption
    var EfsPVar<final>:?t = false
    EfsPVarRead:?t = EfsPVar

# A struct: data of the module alone
efs_struct := struct:
    EfsSData:int = EfsData

efs_module := module:
    EfsInnerData<public>:int = 7
    efs_inner<public> := class:
        EfsInnerFinal<public><final>:int = 1
        EfsInnerRead<public>:int = EfsInnerFinal
        EfsInnerModuleData<public>:int = EfsInnerData
        var EfsInnerVar<public><final>:int = 2
        EfsInnerVarRead<public>:int = EfsInnerVar
