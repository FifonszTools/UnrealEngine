# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# A type alias as a value where a type with constraints is expected: an alias of a class, of a struct, of an interface and of an instance of a parametric class has what the class satisfies, an alias of an alias too; the constructor of the class is accessible or not where the alias is defined, whatever the place of the use; and an alias of an array, an option and a tuple, and `string`, are values of `type`. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

ka_concrete := class{X:int = 1}
ka_concrete_alias := ka_concrete
ka_castable := class<castable>{}
ka_castable_alias := ka_castable
ka_alias_of_alias := ka_castable_alias
ka_struct := struct{X:int = 0}
ka_struct_alias := ka_struct
ka_interface := interface<castable>{}
ka_interface_alias := ka_interface
ka_instance := fn_concrete_box(int)
ka_array := []int
ka_option := ?int
ka_tuple := tuple(int, float)

# The constructor of the class is accessible where the first alias is defined, and not where the second is
ka_module := module:
    c<public> := class<internal>:
    a<public> := c
ka_outer := ka_module.a

# An alias of a class has what the class satisfies
KaConcrete:concrete_subtype(ka_concrete) = ka_concrete_alias
KaCastable:castable_subtype(ka_castable) = ka_castable_alias
KaAliasOfAlias:castable_concrete_subtype(ka_castable) = ka_alias_of_alias
KaStruct:concrete_subtype(any) = ka_struct_alias
KaInterface:castable_subtype(ka_interface) = ka_interface_alias
KaInstance:concrete_subtype(any) = ka_instance
KaSubtype:subtype(ka_concrete) = ka_concrete_alias
KaType:type = ka_castable_alias

KaTake(T:concrete_subtype(ka_module.c)):void = {}
KaInside():void = KaTake(ka_module.a)
KaOuter():void = KaTake(ka_outer)
KaExplicit(t:castable_subtype(ka_castable), X:t):t = X
KaCallExplicit():ka_castable = KaExplicit(ka_castable_alias, ka_castable{})
KaCallExplicitTwice():ka_castable = KaExplicit(ka_alias_of_alias, ka_castable_alias{})

# An alias of a type that is no class, and `string`, have no constraint
KaTakeType(T:type, U:type):void = {}
KaFormers():void = KaTakeType(ka_array, ka_option)
KaString():void = KaTakeType(string, ka_tuple)
