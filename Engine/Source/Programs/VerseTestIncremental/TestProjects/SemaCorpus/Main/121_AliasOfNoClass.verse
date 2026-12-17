# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# A type alias of a type that is no class as a value: an alias of a type former, of `type{..}`, of an enumeration and of a built-in type, and an alias of such an alias, have no constraint and are values of `type`. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

kb_enum := enum{A, B}
kb_enum_alias := kb_enum
kb_enum_alias_of_alias := kb_enum_alias
kb_array := []int
kb_array_alias := kb_array
kb_array_alias_of_alias := kb_array_alias
kb_map := [int]logic
kb_map_alias := kb_map
kb_option := ?float
kb_tuple := tuple(int, float)
kb_tuple_alias := kb_tuple
kb_range := type{_X:float where 0.0 <= _X, _X <= 1.0}
kb_function := int->float
kb_int := int
kb_int_alias := kb_int

KbTake(T:type, U:type):void = {}
KbEnum():void = KbTake(kb_enum_alias, kb_enum_alias_of_alias)
KbFormers():void = KbTake(kb_array_alias, kb_array_alias_of_alias)
KbMap():void = KbTake(kb_map_alias, kb_option)
KbTuple():void = KbTake(kb_tuple_alias, kb_tuple)
KbInt():void = KbTake(kb_int, kb_int_alias)
KbRange():void = KbTake(kb_range, kb_function)
KbType:type = kb_array_alias_of_alias
KbSubtype:subtype(any) = kb_enum_alias
