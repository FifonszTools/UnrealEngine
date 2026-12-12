# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Names that two used modules define, where one of the two definitions is not accessible from the use: each means the accessible one. And definitions of package Verse/Verse that have `@available` with an upload version Main has. Every fact and identifier line `semacompare Main` lists of this file is expected to be `same`.

# Two modules with the same names: not accessible from another module in the first, public in the second
ZafInternal := module:
    zaf_class<internal> := class{}
    zaf_struct<internal> := struct{}
    zaf_interface := interface{}
    zaf_enum<internal> := enum{First, Second}
    zaf_alias<internal> := int
    zaf_default := class{}
    ZafData<internal>:int = 1
    ZafDefaultData:int = 1
    ZafFunction<internal>():int = 1
    ZafModule<internal> := module:
        zaf_inner_class<public> := class{}
ZafPublic := module:
    zaf_class<public> := class{}
    zaf_struct<public> := struct{}
    zaf_interface<public> := interface{}
    zaf_enum<public> := enum{First, Second}
    zaf_alias<public> := float
    zaf_default<public> := class{}
    ZafData<public> := class{}
    ZafDefaultData<public> := class{}
    ZafFunction<public> := class{}
    ZafModule<public> := module:
        zaf_inner_class<public> := class{}

# A module that uses both. In each type position the name means the definition of ZafPublic.
ZafUse := module:
    using{ZafInternal}
    using{ZafPublic}

    # The value domain of data: a class, a struct, an interface, an enumeration and a type alias
    ZafUseClass:?zaf_class = false
    ZafUseStruct:?zaf_struct = false
    ZafUseInterface:?zaf_interface = false
    ZafUseEnum:?zaf_enum = false
    ZafUseAlias:zaf_alias = 1.0

    # A definition with no access level, which has the default of its module
    ZafUseDefault:[]zaf_default = array{}

    # The parameter and the result of a function
    ZafUseSignature(C:zaf_class, S:[]zaf_struct):?zaf_interface = false

    # The right side of a type alias
    zaf_use_alias := ?zaf_class
    zaf_use_map := [zaf_enum]zaf_struct

    # Where the definition that is not accessible is data or a function
    ZafUseNotData:?ZafData = false
    ZafUseNotDefaultData:?ZafDefaultData = false
    ZafUseNotFunction:?ZafFunction = false

    # The module of the `scoped{..}` of data
    ZafUseScoped<scoped{ZafModule}>:int = 1

# A definition and a module of package Verse/Verse with `@available`: Main's upload version is not below theirs
ZafAvailableInterface:?clock = false
ZafAvailableModule<scoped{Easing}>:int = 1
