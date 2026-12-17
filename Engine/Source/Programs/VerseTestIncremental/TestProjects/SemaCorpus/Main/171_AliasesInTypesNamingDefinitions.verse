# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# A type alias or a class written where a type is expected, whose value names a definition of the project: a type alias of the module written before it and after it, a class, a parametric instance, a tuple and a function type over a class, an alias of another module by its qualified name, an alias written in the type of another member, and one alias written in another. A class written so has a member and a super type of the module's classes. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

atn_alias := int
AtnData:(atn_named := atn_alias) = 1
AtnNamedUse:atn_named = 2
AtnLater:(atn_names_later := atn_later) = 1.0
atn_later := float
atn_class := class{}
AtnOption:?(atn_option := ?atn_class) = false
AtnOptionUse:atn_option = false
atn_alias_of_alias := ?(atn_inner_option := ?atn_class)
atn_base := class<computes>{}
AtnSub:(atn_sub := class<computes>(atn_base){}) = atn_sub{}
AtnMember:?(atn_with_member := class{A:?atn_class = false}) = false
AtnFirst:(atn_first := int) = 1
AtnSecond:(atn_second := atn_first) = 2
AtnNested:?(atn_outer := ?(atn_inner := atn_alias)) = false
AtnInnerUse:atn_inner = 3
atn_super_base := class<computes>{}
atn_derived := class<computes>((atn_middle := class<computes>(atn_super_base){})){}
atn_interface := interface{}
atn_implements := class((atn_sub_interface := interface(atn_interface){})){}
atn_parametric(t:type) := class{A:?t = false}
AtnInstance:?(atn_instance := atn_parametric(int)) = false
atn_struct := struct{A:int = 0}
AtnTuple:?(atn_tuple := tuple(atn_struct, int)) = false
AtnFunctionType:?(atn_function_type := atn_class->int) = false
atn_module := module{ atn_public<public> := int }
AtnQualified:(atn_qualified := atn_module.atn_public) = 1
AtnStruct:?(atn_with_field := struct{B:atn_struct = atn_struct{}}) = false
