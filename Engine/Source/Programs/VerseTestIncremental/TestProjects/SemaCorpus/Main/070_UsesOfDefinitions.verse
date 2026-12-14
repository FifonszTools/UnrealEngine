# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Uses of definitions that are accessible, of each level and across modules of the package and of package Digest (Digest/Digest.digest.verse); the parametric type is of 064_TypeIdentifiersByKind.verse and the function with a type variable of 071_GenericCalls.verse: in a type position, as a super type, in the operand of a `using`, as an attribute, in a value and a body, in what a definition overrides, and in the qualifier of a definition's name. Each use is checked as the legacy compiler checks it (Private/Compiler/DefinitionUseChecks.h) and nothing is reported. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact, identifier line, `expr` line and digest line it lists of it is expected to be `same`.

# What is used: a module with definitions of each level, and a module in it
UdLib<public> := module:
    ud_public<public> := class<abstract>:
        UdField<public>:int = 0
        UdProtected<protected>:int = 1
        UdInternal<internal>:int = 2
        UdScoped<scoped{UdUser}>:int = 3
        UdMethod<public>():int = 4
        UdProtectedMethod<protected>():int = 5
        UdAbstract<public>():int
    ud_internal<internal> := class{}
    ud_scoped<scoped{UdUser}> := class{}
    ud_struct<public> := struct{UdX<public>:int = 0}
    ud_interface<public> := interface:
        UdIMethod<public>():int
    ud_enum<public> := enum{UdOne, UdTwo}
    ud_alias<public> := int
    ud_level<public> := scoped{UdUser}
    UdData<public>:int = 6
    UdInternalData<internal>:int = 7
    UdScopedData<scoped{UdUser}>:int = 8
    UdByLevel<ud_level>:int = 9
    UdFunc<public>(X:int):int = X
    UdOver<public>(X:int):int = X
    UdOver<public>(X:float):float = X
    ud_made<public> := class<computes>:
        UdMade<public>:int = 0
    UdFails<public>(X:int)<decides><transacts>:int =
        X > 0
    UdInner<public> := module:
        ud_inner<public> := class{}
        UdInnerData<public>:int = 10
    UdHidden<internal> := module:
        ud_hidden<public> := class{}
        UdHiddenData<public>:int = 11

    # Inside the module each level is accessible
    UdOwnType:?ud_internal = false
    UdOwnScoped:?ud_scoped = false
    UdOwnValue:int = UdInternalData
    UdOwnHidden:?UdHidden.ud_hidden = false
    UdOwnHiddenValue:int = UdHidden.UdHiddenData
    UdOwnBody():int = UdInternalData
    UdOwnBodyScoped():int = UdScopedData
    UdOwnBodyHidden():int = UdHidden.UdHiddenData

    # A module in it sees the internal definitions of the modules around it
    UdNested := module:
        UdNestedType:?ud_internal = false
        UdNestedValue:int = UdInternalData
        UdNestedHidden:?UdHidden.ud_hidden = false
        using{UdHidden}
        UdNestedUsed:?ud_hidden = false

    # The qualifier of a definition's name
    (UdLib:)UdQualified<public>:int = 12

# The uses, in another module of the package
UdUser := module:
    using{UdLib}
    using{UdLib.UdInner}
    UdAlias := import(/incremental.test/SemaCorpus/Main/UdLib/UdInner)

    # A type position
    UdType:?ud_public = false
    UdDotted:?UdLib.ud_public = false
    UdQualifiedType:?(UdLib:)ud_public = false
    UdPath:?(/incremental.test/SemaCorpus/Main/UdLib:)ud_public = false
    UdScopedType:?ud_scoped = false
    UdStruct:?ud_struct = false
    UdInterface:?ud_interface = false
    UdEnum:ud_enum = ud_enum.UdOne
    UdAliasType:ud_alias = 0
    UdParam:?TkTypes.tk_p(int) = false
    UdParamOfType:?TkTypes.tk_p(ud_struct) = false
    UdArray:?[]ud_struct = false
    UdMap:?[int]ud_enum = false
    UdTuple:?tuple(ud_alias, ud_struct) = false
    UdInnerType:?ud_inner = false
    UdInnerDotted:?UdLib.UdInner.ud_inner = false
    UdInnerByAlias:?UdAlias.ud_inner = false
    UdSignature(X:ud_struct, Y:?ud_public):ud_enum = ud_enum.UdTwo
    UdFunctionType:?type{_(:ud_struct):ud_alias} = false
    ud_alias_of_type := ud_public
    ud_alias_of_dotted := UdLib.ud_struct
    ud_members := class:
        UdMember:?ud_public = false
        UdMemberMethod(X:UdLib.ud_enum):ud_alias = 0

    # A super type
    ud_sub := class(ud_public):
        UdAbstract<override>():int = 0
    ud_sub_dotted := class<abstract>(UdLib.ud_public){}
    ud_sub_qualified := class<abstract>((UdLib:)ud_public){}
    ud_impl := class(ud_interface):
        UdIMethod<override>():int = 0
    ud_sub_interface := interface(ud_interface){}
    ud_sub_param := class(TkTypes.tk_p(int)){}

    # What a definition overrides: a public and a protected member
    ud_overrides := class(ud_public):
        UdField<override>:int = 1
        UdProtected<override>:int = 2
        UdScoped<override>:int = 3
        UdMethod<override>():int = 4
        UdProtectedMethod<override>():int = 5
        UdAbstract<override>():int = 6

    # A named level as a specifier
    UdLevelUse<ud_level>:int = 0
    UdLevelDotted<UdLib.ud_level>:int = 0

    # A value
    UdValue:int = UdData
    UdValueDotted:int = UdLib.UdData
    UdValueQualified:int = (UdLib:)UdData
    UdValueScoped:int = UdScopedData
    UdValueByLevel:int = UdByLevel
    UdValueInner:int = UdInnerData
    UdValueInnerDotted:int = UdLib.UdInner.UdInnerData
    UdValueEnum:ud_enum = UdLib.ud_enum.UdTwo
    UdValueOfQualified:int = UdQualified

    # A body
    UdBody():int = UdData
    UdBodyDotted():int = UdLib.UdData
    UdBodyQualified():int = (UdLib:)UdData
    UdBodyScoped():int = UdScopedData
    UdBodyInner():int = UdLib.UdInner.UdInnerData
    UdCall():int = UdFunc(1)
    UdCallDotted():int = UdLib.UdFunc(1)
    UdOverInt():int = UdOver(1)
    UdOverFloat():float = UdOver(1.0)
    UdMemberOfValue(X:ud_public):int = X.UdField
    UdMethodOfValue(X:ud_public):int = X.UdMethod()
    UdScopedOfValue(X:ud_public):int = X.UdScoped
    UdStructMember(X:ud_struct):int = X.UdX
    UdLocalType():int =
        L:?ud_public = false
        0
    UdLocalDotted():int =
        L:?UdLib.ud_struct = false
        0
    UdLocalQualified():int =
        L:?(UdLib:)ud_enum = false
        0
    UdLocalAlias():ud_alias =
        L:ud_alias = 0
        L
    UdEnumerator():ud_enum = ud_enum.UdOne

    # An archetype, `return`, `not`, `and` and `or`, and a member of the result of a call of a function with type variables
    UdArchetype:ud_made = ud_made{UdMade := UdData}
    UdArchetypeDotted():UdLib.ud_made = UdLib.ud_made{UdMade := UdLib.UdData}
    UdArchetypeStruct():ud_struct = ud_struct{UdX := UdScopedData}
    UdReturn():int =
        return UdData
    UdNot()<decides><transacts>:void =
        not UdFails[UdData]
    UdAnd()<decides><transacts>:int =
        UdFails[UdData] and UdFails[UdInnerData]
    UdOr():int =
        UdFails[UdData] or UdLib.UdData
    UdMemberOfGeneric():int = GcId(ud_made{}).UdMade
    UdMemberOfGenericDotted():int = GcId(UdLib.ud_made{}).UdMade

    # The condition and the clauses of an `if`, a definition in a condition, and the body of a `loop`
    UdIf():int =
        if (UdFails[UdData]):
            UdData
        else:
            UdLib.UdData
    UdIfDefinition():int =
        if (X := UdFails[UdInnerData]) then X else UdData
    UdIfElseIf(X:ud_enum):int =
        if (X = ud_enum.UdOne):
            UdData
        else if (UdFails[UdLib.UdData]):
            UdInnerData
        else:
            UdScopedData
    UdLoop():int =
        loop:
            if (UdFails[UdData]) { break }
        UdData

    # A member reads the protected member of its super class
    ud_reads := class(ud_public):
        UdAbstract<override>():int = UdProtected
        UdReadsMethod():int = UdProtectedMethod()

# Uses of the definitions of package Digest, which this package depends on
UdDigest := module:
    using{DigestModule}
    UdDigestType:?digest_class = false
    UdDigestInner:?digest_inner_class = false
    UdDigestDotted:?DigestModule.digest_inner_class = false
    UdDigestDeep:?DigestModule.DigestDeep.digest_deep_class = false
    UdDigestEnum:digest_enum = digest_enum.A
    UdDigestAlias:digest_alias = 0
    UdDigestValue:int = DigestData
    UdDigestBody():int = DigestFunc(DigestData)
    UdDigestMember(X:digest_class):int = X.Field
    ud_digest_sub := class(digest_class){}
    ud_digest_impl := class(digest_interface):
        Method<override>():void = {}

# Definitions at the top of the package's module, each a member of the snippet of its own, and uses of them from a module
ud_top<public> := class{}
UdTopData<public>:int = 13
UdTopOther<public>:int = 14
UdTopUser := module:
    UdTopType:?ud_top = false
    UdTopValue:int = UdTopData
    UdTopBody():int = UdTopData
    UdTopNoUse():int = 15
