# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Module-level data definitions whose type names a class, struct, interface, enum or type alias of the source. Every fact `semacompare Main` lists of this file is expected to be `same`.

# Classes, structs and interfaces. A class value at module scope needs a constructor with no effects, hence <computes>.
nominal_class := class<computes>{}
nominal_final_class := class<final><computes>{}
nominal_plain_class := class{}
nominal_abstract_class := class<abstract>{}
nominal_unique_class := class<unique>{}
nominal_concrete_class := class<concrete>{}
nominal_persistable_class := class<final><persistable>{}
nominal_public_class<public> := class<internal>{}
nominal_struct := struct<computes>{}
nominal_concrete_struct := struct<concrete>{}
nominal_persistable_struct := struct<persistable>{}
nominal_interface := interface{}

# Enums
nominal_enum := enum{First, Second}
nominal_open_enum := enum<open>{First, Second}
nominal_empty_enum := enum{}

# A class as a value domain: the negative type is the negative class
ClassValue:nominal_class = nominal_class{}
ClassValueAgain:nominal_class = nominal_class{}
FinalClassValue:nominal_final_class = nominal_final_class{}
PlainClassOption:?nominal_plain_class = false
AbstractClassOption:?nominal_abstract_class = false
UniqueClassOption:?nominal_unique_class = false
ConcreteClassOption:?nominal_concrete_class = false
PersistableClassOption:?nominal_persistable_class = false
PublicClassOption<public>:?nominal_public_class = false
StructValue:nominal_struct = nominal_struct{}
ConcreteStructOption:?nominal_concrete_struct = false
PersistableStructOption:?nominal_persistable_struct = false
InterfaceOption:?nominal_interface = false
InterfaceArray:[]nominal_interface = array{}

# A class that is declared after its use
LaterClassOption:?nominal_later_class = false
nominal_later_class := class{}

# An enum as a value domain
EnumValue:nominal_enum = nominal_enum.First
EnumValueAgain:nominal_enum = nominal_enum.Second
OpenEnumValue:nominal_open_enum = nominal_open_enum.First
EmptyEnumOption:?nominal_empty_enum = false

# Type aliases
alias_int := int
alias_any<public> := any
alias_string := string
alias_type := type
alias_int_array := []int
alias_int_map := [int]float
alias_int_option := ?int
alias_tuple := tuple(int, float)
alias_alias := alias_int
alias_alias_alias := alias_alias
alias_class := nominal_class
alias_interface := nominal_interface
alias_enum := nominal_enum
alias_class_option := ?nominal_class
alias_class_option_alias := alias_class_option
alias_class_enum_tuple := tuple(nominal_class, nominal_enum)
alias_enum_class_map := [nominal_enum]nominal_class
alias_later_alias := alias_later
alias_later := []nominal_later_class

# A type alias as a value domain: the alias type, which names what it is an alias of
AliasInt<public>:alias_int = 1
AliasIntAgain:alias_int = 2
AliasAny:alias_any = 1
AliasString:alias_string = "a"
AliasType:alias_type = int
AliasIntArray:alias_int_array = array{}
AliasIntMap:alias_int_map = map{}
AliasIntOption:alias_int_option = false
AliasTuple:alias_tuple = (1, 2.0)
AliasAlias:alias_alias = 3
AliasAliasAlias:alias_alias_alias = 4
AliasEnum:alias_enum = nominal_enum.First

# An alias of a class has two alias types, as the class has a negative class
AliasClass:alias_class = nominal_class{}
AliasClassAgain:alias_class = nominal_class{}
AliasInterface:?alias_interface = false
AliasClassOption:alias_class_option = false
AliasClassOptionAgain:alias_class_option = false
AliasClassOptionAlias:alias_class_option_alias = false
AliasClassEnumTuple:alias_class_enum_tuple = (nominal_class{}, nominal_enum.First)
AliasEnumClassMap:alias_enum_class_map = map{}
AliasLaterAlias:alias_later_alias = array{}

# Type formers of classes, enums and type aliases
ClassArray:[]nominal_class = array{}
StructArray:[]nominal_struct = array{}
EnumOption:?nominal_enum = false
EnumToClass:[nominal_enum]nominal_class = map{}
AliasIntToClass:[alias_int]nominal_class = map{}
ClassEnumTuple:tuple(nominal_class, nominal_enum) = (nominal_class{}, nominal_enum.First)
AliasIntArrayArray:[]alias_int_array = array{}
AliasClassOptionArray:[]alias_class_option = array{}
AliasEnumOption:?alias_enum = false
AliasTupleOfAliases:tuple(alias_int, alias_class, alias_enum) = (1, nominal_class{}, nominal_enum.First)
StructOptionArrayMap:[int][]?nominal_struct = map{}
