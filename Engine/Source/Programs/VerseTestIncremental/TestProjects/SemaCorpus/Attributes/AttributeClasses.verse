# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Attribute classes of the source: classes below the built-in `attribute`, in a package whose Verse path is one of Epic's, where `attribute` and the `attribscope_*` classes may be named. `Main/065_AttributeClasses.verse` uses them from a package of a user. Every definition here is valid: `semacompare Attributes` lists no glitch, and every fact it lists is expected to be `same` but `castable` of an attribute class, which is not handled.

# One for each kind of definition, written as `@..` before it
@attribscope_module
ac_module<public> := class(attribute){}
@attribscope_class
ac_class<public> := class(attribute){}
@attribscope_struct
ac_struct<public> := class(attribute){}
@attribscope_interface
ac_interface<public> := class(attribute){}
@attribscope_enum
ac_enum<public> := class(attribute){}
@attribscope_enumerator
ac_enumerator<public> := class(attribute){}
@attribscope_data
ac_data<public> := class(attribute){}
@attribscope_function
ac_function<public> := class(attribute){}
@attribscope_typedefinition
ac_alias<public> := class(attribute){}
@attribscope_scopeddefinition
ac_level<public> := class(attribute){}
@attribscope_attribclass
ac_attribute_class<public> := class(attribute){}

# One for several kinds, one written as `@..` alone and one as `<..>` alone
@attribscope_class @attribscope_struct @attribscope_interface @attribscope_enum @attribscope_data @attribscope_function
ac_several<public> := class(attribute){}
@attribscope_attribute @attribscope_class @attribscope_data
ac_prefix<public> := class(attribute){}
@attribscope_specifier @attribscope_name @attribscope_class @attribscope_data @attribscope_function
ac_specifier<public> := class(attribute){}

# On a name, and on the macro of a class, a struct, an interface and an enumeration
@attribscope_name @attribscope_module @attribscope_class @attribscope_struct @attribscope_interface @attribscope_enum @attribscope_data @attribscope_function @attribscope_typedefinition @attribscope_scopeddefinition
ac_name<public> := class(attribute){}
@attribscope_class @attribscope_classmacro
ac_class_macro<public> := class(attribute){}
@attribscope_struct @attribscope_structmacro
ac_struct_macro<public> := class(attribute){}
@attribscope_interface @attribscope_interfacemacro
ac_interface_macro<public> := class(attribute){}
@attribscope_enum @attribscope_enummacro
ac_enum_macro<public> := class(attribute){}
@attribscope_class @attribscope_struct @attribscope_interface @attribscope_effect
ac_effect<public> := class(attribute){}

# Below another attribute class, with a data member, and one that an attribute class of the source is on
@attribscope_class @attribscope_data
ac_derived<public> := class(ac_class){}
@attribscope_class
ac_with_data<public> := class<computes>(attribute){AcValue<public>:int = 0}
@ac_attribute_class @attribscope_class
ac_attributed<public> := class(attribute){}
@ac_class @attribscope_data
ac_attributed_by_class<public> := class(attribute){}

# A type alias of one, and one in a module of the package
ac_class_alias<public> := ac_class
ac_inner_module<public> := module:
    @attribscope_class @attribscope_data
    ac_inner<public> := class(attribute){}
    ac_inner_alias<public> := ac_inner

# Each on what it allows, in the package that defines them
@ac_module
ac_used_module<public> := module{}
@ac_class
ac_used_class<public> := class{}
@ac_struct
ac_used_struct<public> := struct{}
@ac_interface
ac_used_interface<public> := interface{}
@ac_enum
ac_used_enum<public> := enum:
    @ac_enumerator
    AcUsedFirst
    AcUsedSecond
@ac_data
AcUsedData<public>:int = 0
@ac_function
AcUsedFunction<public>():void = {}
@ac_alias
ac_used_alias<public> := int
@ac_level
ac_used_level<public> := scoped{ac_used_module}
@ac_class
ac_used_parametric<public>(t:type) := class{}
@ac_function
ac_used_parametric_function<public>(t:type) := class{}
@ac_interface
ac_used_parametric_interface<public>(t:type) := interface{}
ac_used_members<public> := class:
    @ac_data
    AcMember<public>:int = 0
    @ac_function
    AcMethod<public>():void = {}
    @ac_derived
    var AcVar<public>:int = 0
ac_used_interface_members<public> := interface:
    @ac_function
    AcInterfaceMethod<public>():void
ac_used_struct_members<public> := struct:
    @ac_data
    AcStructMember<public>:int = 0

# Written as `<..>`: on a name and on a macro
ac_named_class<ac_name><public> := class{}
ac_named_struct<ac_name><public> := struct{}
ac_named_interface<ac_name><public> := interface{}
ac_named_enum<ac_name><public> := enum{AcNamedFirst}
AcNamedData<ac_name><public>:int = 0
AcNamedFunction<ac_name><public>():void = {}
ac_named_alias<ac_name><public> := int
ac_named_module<ac_name><public> := module{}
ac_named_level<ac_name><public> := scoped{ac_named_module}
ac_macro_class<public> := class<ac_class_macro>{}
ac_macro_struct<public> := struct<ac_struct_macro>{}
ac_macro_interface<public> := interface<ac_interface_macro>{}
ac_macro_enum<public> := enum<ac_enum_macro>{AcMacroFirst}
ac_effect_class<public> := class<ac_effect>{}
ac_effect_struct<public> := struct<ac_effect>{}
ac_effect_interface<public> := interface<ac_effect>{}
ac_specified_class<ac_specifier><public> := class{}
ac_specified_members<public> := class:
    AcSpecifiedData<ac_specifier><public>:int = 0
    AcSpecifiedMethod<ac_specifier><public>():void = {}

# Several on one definition, and with the specifiers of the language beside them
@ac_several @ac_prefix @ac_derived
ac_all<public> := class<abstract><ac_class_macro>{}
@ac_several
@ac_data
AcTwoLines<public>:int = 0

# Through a type alias and from the module, with `using`
@ac_class_alias
ac_through_alias<public> := class{}
using{ac_inner_module}
@ac_inner
ac_through_using<public> := class{}
@ac_inner_alias
ac_through_inner_alias<public> := class{}
