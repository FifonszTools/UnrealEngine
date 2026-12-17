# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The checks of a persistable class and struct, and of a class and an interface over a data member that overrides one or has the name of one. Every definition here is valid, beside each rule of the checks: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

# What the members name: a persistable struct, class and enumeration, aliases of them, and types that are not persistable
pv_alias_int := int
pv_struct := struct<persistable>{A:int = 0}
pv_class := class<final><persistable>{A:int = 0}
pv_enum := enum<persistable>{PvOne, PvTwo}
pv_alias_struct := pv_struct
pv_plain_class := class{}
pv_plain_struct := struct{}
pv_plain_enum := enum{PvPlainOne}
pv_iface := interface{}

# A persistable class with a member of each type that is persistable, and of each container of them
pv_class_members := class<final><persistable>:
    PvInt:int
    PvFloat:float
    PvLogic:logic
    PvChar:char
    PvChar32:char32
    PvString:string
    PvTuple:tuple(int, logic)
    PvArray:[]int
    PvMap:[int]float
    PvOption:?int
    PvAlias:pv_alias_int
    PvStruct:pv_struct
    PvClass:pv_class
    PvEnum:pv_enum
    PvAliasStruct:pv_alias_struct
    PvOptionArray:?[]int
    PvMapStruct:[int]pv_struct
    PvArrayClass:[]pv_class
    PvTupleNested:tuple(int, tuple(pv_struct, ?pv_enum))
    PvOptionEnum:?pv_enum
    PvMapEnumKey:[pv_enum]int
    PvArrayArray:[][]int
    PvFalse:false
    PvEmptyTuple:tuple()

# The same of a persistable struct
pv_struct_members := struct<persistable>:
    PvInt:int
    PvFloat:float
    PvLogic:logic
    PvChar:char
    PvChar32:char32
    PvString:string
    PvTuple:tuple(int, logic)
    PvArray:[]int
    PvMap:[int]float
    PvOption:?int
    PvAlias:pv_alias_int
    PvStruct:pv_struct
    PvClass:pv_class
    PvEnum:pv_enum
    PvAliasStruct:pv_alias_struct
    PvOptionArray:?[]int
    PvMapStruct:[int]pv_struct
    PvArrayClass:[]pv_class
    PvTupleNested:tuple(int, tuple(pv_struct, ?pv_enum))
    PvOptionEnum:?pv_enum
    PvMapEnumKey:[pv_enum]int
    PvArrayArray:[][]int
    PvFalse:false
    PvEmptyTuple:tuple()

# A persistable class with a method, with `concrete`, with members that have a level, that names itself, and two that name each other
pv_with_method := class<final><persistable>{PvData:int = 0, PvMethod():int = 1}
pv_concrete := class<final><concrete><persistable>{PvData:int = 0}
pv_levels := class<final><persistable>{PvPublic<public>:int = 0, PvPrivate<private>:logic = false, PvProtected<protected>:?int = false}
pv_self := class<final><persistable>{PvNext:?pv_self = false}
pv_first := class<final><persistable>{PvSecond:?pv_second = false}
pv_second := class<final><persistable>{PvFirsts:[]pv_first}

# A class and a struct that are not persistable have members of any type
pv_not_class := class<final>{PvAny:any = 0, PvPlain:pv_plain_class, PvIface:?pv_iface = false}
pv_not_struct := struct{PvComparable:comparable = 0, PvPlainEnum:pv_plain_enum = pv_plain_enum.PvPlainOne, PvPlainStruct:pv_plain_struct}

# `persistable` by its qualified name is the specifier
pv_qualified := class<final><(/Verse.org/Verse:)persistable>{PvInt:int = 0}
pv_names_qualified := struct<persistable>{PvQualified:pv_qualified}

# Data members and what the class inherits of their name: a member of the name of one the class cannot access has no `override`, one over a member of a class or of an interface has it, and the members of an interface that inherits from another have other names
pv_base := class{PvShared:int = 0, PvHidden<private>:int = 0, var PvVar:int = 0}
pv_data_iface := interface{PvOfIface:int = 0}
pv_data_iface2 := interface(pv_data_iface){PvOfIface2:int = 0}
pv_over := class(pv_base, pv_data_iface2):
    PvShared<override>:int = 1
    PvHidden:int = 1
    var PvVar<override>:int = 1
    PvOfIface<override>:int = 1
    PvOfIface2<override>:int = 1
    PvOwn:int = 0
pv_over_leaf := class(pv_over){PvShared<override>:int = 2, PvOwn<override>:int = 2, PvHidden<override>:int = 2}
