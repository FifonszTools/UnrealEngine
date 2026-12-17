# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Attribute classes with members, for the arguments of an attribute, in a package whose Verse path is one of Epic's, where `attribute` and the `attribscope_*` classes may be named; and the arguments of the built-in `deprecated` and `available`, which only such a package may name. `Main/123_AttributeArguments.verse` and `Main/124_AttributeArgumentNames.verse` use the classes from a package of a user. Every definition here is valid: `semacompare Attributes` lists no glitch of this file, and every fact it lists of it is expected to be `same` but the digest lines of a definition whose attribute has arguments, which are not handled.

# `available` is of this module
using{/Verse.org/Native}

# The class of a value that is an argument
aa_inner<public> := class<computes>:
    InnerText<public>:string = ""
    InnerCount<public>:int = 0

# One for each kind of definition
@attribscope_module @attribscope_class @attribscope_struct @attribscope_interface @attribscope_enum @attribscope_enumerator @attribscope_data @attribscope_function @attribscope_typedefinition
aa_note<public> := class<computes>(attribute):
    Text<public>:string = ""
    Count<public>:int = 0

# A member of each kind of value
@attribscope_data @attribscope_function
aa_values<public> := class<computes>(attribute):
    AnInt<public>:int = 0
    AFloat<public>:float = 0.0
    ALogic<public>:logic = false
    AChar<public>:char = 'a'
    AString<public>:string = ""
    Ints<public>:[]int = array{}
    Strings<public>:[]string = array{}
    MaybeInt<public>:?int = false
    Inner<public>:aa_inner = aa_inner{}

# A member with no default value
@attribscope_data
aa_required<public> := class<computes>(attribute):
    Needed<public>:int

# One that is written as a specifier
@attribscope_data @attribscope_class @attribscope_name @attribscope_specifier
aa_specifier<public> := class<computes>(attribute):
    Level<public>:int = 0

# An attribute class that carries itself, with an argument
@attribscope_class @attribscope_attribclass
@aa_meta{Meta := 1}
aa_meta<public> := class<computes>(attribute):
    Meta<public>:int = 0

# An attribute class that carries another, and whose member carries the class
@attribscope_data
@aa_meta{Meta := 2}
aa_carrier<public> := class<computes>(attribute):
    @aa_carrier{Carried := 1}
    Carried<public>:int = 0

# The arguments of `deprecated`
AaNew<public>:int = 0
@deprecated{Message := "Use AaNew instead."}
AaOld:int = 0
@deprecated{Message := "Use AaNew instead.", DiscontinuedAtFNVersion := 9999}
AaOlder:int = 0
@deprecated{}
AaOldest():int = 0
@deprecated{Message := "Use another class instead."}
aa_old_class := class:
    @deprecated{Message := "Use AaOther instead."}
    AaOldMember:int = 0
    AaOther:int = 0

# The arguments of `available`
@available{MinUploadedAtFNVersion := 1000}
AaAvailable:int = 0
@available{MinUploadedAtFNVersion := 1000}
aa_available_class := class:
    @available{MinUploadedAtFNVersion := 2000}
    AaAvailableMember:int = 0
@available{MinUploadedAtFNVersion := 1000}
AaAvailableFunction():int = 0

# The accessors of a `var`: `getter(..)` and `setter(..)` name methods of the class the `var` is in, which only such a package may do. A member with accessors has no value, or `external{}`.
aa_accessor_key := enum{AaKey}

aa_with_accessors := class:
    var AaCount<getter(GetAaCount)><setter(SetAaCount)>:int = external{}
    GetAaCount(:(/Verse.org/Verse:)accessor)<transacts>:int = 0
    SetAaCount(:(/Verse.org/Verse:)accessor, :int)<transacts>:void = {}

    var AaFlag<getter(GetAaFlag)><setter(SetAaFlag)>:logic
    GetAaFlag(:(/Verse.org/Verse:)accessor)<transacts>:logic = false
    SetAaFlag(:(/Verse.org/Verse:)accessor, :logic)<transacts>:void = {}

aa_accessors_interface := interface:
    var AaTotal<getter(GetAaTotal)><setter(SetAaTotal)>:float
    GetAaTotal(:(/Verse.org/Verse:)accessor)<transacts>:float
    SetAaTotal(:(/Verse.org/Verse:)accessor, :float)<transacts>:void

# Accessors that are overloads: each level of a struct or of a map has an accessor of its number of parameters, and the first parameter of each is `accessor`. A `var` with a map in it has a `remover(..)` too, with an accessor for each level that is an entry of a map.
aa_accessor_struct := struct:
    AaField:int = 0

aa_with_overloaded_accessors := class:
    var AaStruct<getter(GetAaStruct)><setter(SetAaStruct)>:aa_accessor_struct = external{}
    GetAaStruct(:(/Verse.org/Verse:)accessor)<transacts>:aa_accessor_struct = aa_accessor_struct{}
    GetAaStruct(:(/Verse.org/Verse:)accessor, :string)<transacts>:int = 0
    SetAaStruct(:(/Verse.org/Verse:)accessor, :aa_accessor_struct)<transacts>:void = {}
    SetAaStruct(:(/Verse.org/Verse:)accessor, :string, :int)<transacts>:void = {}

    var AaMap<getter(GetAaMap)><setter(SetAaMap)><remover(RemoveAaMap)>:[string]int = external{}
    GetAaMap(:(/Verse.org/Verse:)accessor)<transacts>:[string]int = map{}
    GetAaMap(:(/Verse.org/Verse:)accessor, :string)<transacts><decides>:int =
        false?
        0
    SetAaMap(:(/Verse.org/Verse:)accessor, :[string]int)<transacts>:void = {}
    SetAaMap(:(/Verse.org/Verse:)accessor, :string, :int)<transacts>:void = {}
    RemoveAaMap(:(/Verse.org/Verse:)accessor, :string)<transacts>:void = {}

# A `var` of a subclass with the accessors the class inherits, beside an override of a method that is no accessor
aa_accessors_base := class:
    GetAaInherited(:(/Verse.org/Verse:)accessor)<transacts>:int = 0
    SetAaInherited(:(/Verse.org/Verse:)accessor, :int)<transacts>:void = {}
    AaPlain()<transacts>:int = 0

aa_accessors_sub := class(aa_accessors_base):
    var AaInherited<getter(GetAaInherited)><setter(SetAaInherited)>:int = external{}
    AaPlain<override>()<transacts>:int = 1

# A read and a write of a member with accessors
AaUseAccessors(Object:aa_with_accessors)<transacts>:int =
    set Object.AaCount = Object.AaCount + 1
    Object.AaCount

# A removal of a key of a member with accessors
AaRemoveThroughAccessors(Object:aa_with_overloaded_accessors)<transacts>:void =
    set Object.AaMap["a"] : false

# An override of an overload of the accessors' name that is no accessor: its first parameter is not `accessor`. An overload with no parameter is none either.
aa_overload_base := class:
    var AaLevel<getter(GetAaLevel)><setter(SetAaLevel)>:int = external{}
    GetAaLevel(:(/Verse.org/Verse:)accessor)<transacts>:int = 0
    GetAaLevel(:aa_accessor_key, :string)<transacts>:int = 0
    GetAaLevel()<transacts>:int = 0
    SetAaLevel(:(/Verse.org/Verse:)accessor, :int)<transacts>:void = {}
    SetAaLevel(:aa_accessor_key, :string, :int)<transacts>:void = {}

aa_overload_sub := class(aa_overload_base):
    GetAaLevel<override>(:aa_accessor_key, :string)<transacts>:int = 1
    SetAaLevel<override>(:aa_accessor_key, :string, :int)<transacts>:void = {}

# A `var` of a map of maps with accessors and a remover of each level that is an entry of a map, which a package of a use removes a key of (`Main/338_RemoverAccessorsAndWeakMapRemoval.verse`)
aa_with_remover<public> := class:
    var AaEntries<public><getter(GetAaEntries)><setter(SetAaEntries)><remover(RemoveAaEntries)>:[string][int]int = external{}
    GetAaEntries(:(/Verse.org/Verse:)accessor)<transacts>:[string][int]int = map{}
    GetAaEntries(:(/Verse.org/Verse:)accessor, :string)<transacts><decides>:[int]int =
        false?
        map{}
    GetAaEntries(:(/Verse.org/Verse:)accessor, :string, :int)<transacts><decides>:int =
        false?
        0
    SetAaEntries(:(/Verse.org/Verse:)accessor, :[string][int]int)<transacts>:void = {}
    SetAaEntries(:(/Verse.org/Verse:)accessor, :string, :[int]int)<transacts>:void = {}
    SetAaEntries(:(/Verse.org/Verse:)accessor, :string, :int, :int)<transacts>:void = {}
    RemoveAaEntries(:(/Verse.org/Verse:)accessor, :string)<transacts>:void = {}
    RemoveAaEntries(:(/Verse.org/Verse:)accessor, :string, :int)<transacts><decides>:void =
        false?
