# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# `weak_map(k, v)` where a type is written: of a parameter, a result, a member, a local and a type alias, with a class, an interface, a struct, an enum, a tuple, an option, an array, a map, and an instance of a parametric class as its arguments; and a `var` of a module of that type, whose key is a class with `module_scoped_var_weak_map_key`: in this package because the specifier is epic-internal. Every definition here is valid: `semacompare Attributes` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

wm_class := class<unique> {}
wm_sub_class := class(wm_class) {}
wm_struct := struct {}
wm_enum := enum{A, B}
wm_interface := interface<unique> {}
wm_parametric(t:type) := class<unique> {}

WmClassKey(Data:weak_map(wm_class, wm_struct)):weak_map(wm_class, wm_struct) = Data
WmIntKey(Data:weak_map(int, string)):void = {}
WmEnumKey(Data:weak_map(wm_enum, ?int)):void = {}
WmTupleKey(Data:weak_map(tuple(int, logic), []float)):void = {}
WmOptionKey(Data:weak_map(?int, [string]int)):void = {}
WmArrayKey(Data:weak_map([]float, int)):void = {}
WmInterfaceKey(Data:weak_map(wm_interface, int)):void = {}
WmComparableKey(Data:weak_map(comparable, any)):void = {}
WmLogicKey(Data:weak_map(logic, false)):void = {}
WmNested(Data:[]weak_map(int, int), Other:?weak_map(char, weak_map(int, int))):void = {}
WmInstanceKey(Data:weak_map(wm_parametric(int), wm_parametric(float))):void = {}

wm_alias := weak_map(int, int)
WmAlias(Data:wm_alias):wm_alias = Data
WmAliasResult():weak_map(int, int) = WmAlias(map{1 => 2})

wm_holder := class:
    Member:weak_map(wm_class, int) = map{}
    var Mutable:weak_map(wm_class, int) = map{}
    Method(X:weak_map(wm_class, int)):weak_map(wm_class, int) = X

wm_parametric_holder(t:type) := class:
    Data:weak_map(int, t) = map{}

# A weak map of a subclass key, and a map, is a weak map of the class key
WmSubtype(Data:weak_map(wm_sub_class, wm_struct), Map:[wm_sub_class]wm_struct):void =
    FromWeakMap:weak_map(wm_class, wm_struct) = Data
    FromMap:weak_map(wm_class, wm_struct) = Map

WmLocal(Key:wm_class)<transacts><decides>:int =
    var Data:weak_map(wm_class, int) = map{}
    set Data[Key] = 1
    Other:weak_map(wm_class, int) = Data
    Other[Key]

# A `var` of a module
wm_key := class<unique><allocates><computes><module_scoped_var_weak_map_key> {}
wm_parametric_key(t:type) := class<unique><module_scoped_var_weak_map_key> {}
wm_key_alias := wm_key
wm_var_alias := weak_map(wm_key_alias, int)

var WmVarInt:weak_map(wm_key, int) = map{}
var WmVarStruct:weak_map(wm_key, wm_struct) = map{}
var WmVarOption:weak_map(wm_key, ?wm_key) = map{}
var WmVarAlias:wm_var_alias = map{}
var WmVarInstanceKey:weak_map(wm_parametric_key(int), int) = map{}

wm_module := module:
    wm_inner_key<public> := class<unique><module_scoped_var_weak_map_key> {}
    var WmVarInner<public>:weak_map(wm_inner_key, int) = map{}

var WmVarOuter:weak_map(wm_module.wm_inner_key, []int) = map{}

WmVarUse(Key:wm_key)<transacts><decides>:int =
    set WmVarInt[Key] = 1
    WmVarInt[Key]

# A `var` of a module whose key and whose value are written with an alias of a class, used with the class and with a subclass: the legacy compiler joins what is used into the types of the `var`, and has the class where the alias is written.
wm_sub_key := class(wm_key) {}
wm_value := class {}
wm_sub_value := class(wm_value) {}
wm_value_alias := wm_value

var WmVarAliasKey:weak_map(wm_key_alias, int) = map{}
var WmVarAliasValue:weak_map(wm_key, wm_value_alias) = map{}

WmVarAliasUse(Key:wm_key, SubKey:wm_sub_key, Value:wm_value, SubValue:wm_sub_value)<transacts><decides>:wm_value =
    set WmVarAliasKey[Key] = 2
    set WmVarAliasKey[SubKey] = 3
    set WmVarAliasValue[Key] = Value
    set WmVarAliasValue[Key] = SubValue
    WmVarAliasValue[Key]
