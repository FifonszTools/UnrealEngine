# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Attribute classes of the source: the classes below the built-in `attribute` that the package `Attributes` defines (`Attributes/AttributeClasses.verse`), used here from a package of a user, each on what it allows. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`. No parametric type, whose function has no return type: the join and the meet of a pair with one are not handled.

using{/UnrealEngine.com/SemaCorpusAttributes}

# Each on the kind of definition it allows, written as `@..` before it
@ac_module
ac_on_module := module{}
@ac_class
ac_on_class := class{}
@ac_struct
ac_on_struct := struct{}
@ac_interface
ac_on_interface := interface{}
@ac_enum
ac_on_enum := enum:
    @ac_enumerator
    AcOnFirst
    AcOnSecond
@ac_data
AcOnData:int = 0
@ac_function
AcOnFunction():void = {}
@ac_alias
ac_on_alias := int
@ac_level
ac_on_level := scoped{ac_on_module}
ac_on_members := class:
    @ac_data
    AcOnMember:int = 0
    @ac_function
    AcOnMethod():void = {}
    @ac_derived
    var AcOnVar:int = 0
ac_on_interface_members := interface:
    @ac_function
    AcOnInterfaceMethod():void
ac_on_struct_members := struct:
    @ac_data
    AcOnStructMember:int = 0

# One for several kinds, one that is a prefix alone, one below another attribute class and one with a data member
@ac_several
ac_several_class := class{}
@ac_several
ac_several_struct := struct{}
@ac_several
ac_several_interface := interface{}
@ac_several
ac_several_enum := enum{AcSeveralFirst}
@ac_several
AcSeveralData:int = 0
@ac_several
AcSeveralFunction():void = {}
@ac_prefix
ac_prefix_class := class{}
@ac_prefix
AcPrefixData:int = 0
@ac_derived
ac_derived_class := class{}
@ac_with_data
ac_with_data_class := class{}
@ac_attributed
ac_attributed_class := class{}
@ac_attributed_by_class
AcAttributedData:int = 0

# Written as `<..>`: on a name, on a macro and as a specifier alone
ac_name_class<ac_name> := class{}
ac_name_struct<ac_name> := struct{}
ac_name_interface<ac_name> := interface{}
ac_name_enum<ac_name> := enum{AcNameFirst}
AcNameData<ac_name>:int = 0
AcNameFunction<ac_name>():void = {}
ac_name_alias<ac_name> := int
ac_name_module<ac_name> := module{}
ac_name_level<ac_name> := scoped{ac_name_module}
ac_name_public<ac_name><public> := class{}
ac_class_macro_class := class<ac_class_macro>{}
ac_struct_macro_struct := struct<ac_struct_macro>{}
ac_interface_macro_interface := interface<ac_interface_macro>{}
ac_enum_macro_enum := enum<ac_enum_macro>{AcMacroEnumFirst}
ac_effect_on_class := class<ac_effect>{}
ac_effect_on_struct := struct<ac_effect>{}
ac_effect_on_interface := interface<ac_effect>{}
ac_specifier_class<ac_specifier> := class{}
ac_specifier_members := class:
    AcSpecifierData<ac_specifier>:int = 0
    AcSpecifierMethod<ac_specifier>():void = {}

# Several on one definition, and with the specifiers of the language beside them
@ac_several @ac_prefix @ac_derived
ac_all_class<ac_name><public> := class<abstract><ac_class_macro><ac_effect>{}
@ac_several
@ac_data
AcTwoLinesData<ac_name><internal>:int = 0

# Through a type alias, and from a module of the package: with a `using` of the module
@ac_class_alias
ac_alias_class := class{}
ac_using_module := module:
    using{/UnrealEngine.com/SemaCorpusAttributes/ac_inner_module}
    @ac_inner
    ac_inner_class<public> := class{}
    @ac_inner_alias
    ac_inner_alias_class<public> := class{}
    ac_inner_members<public> := class:
        @ac_inner
        AcInnerMember<public>:int = 0
