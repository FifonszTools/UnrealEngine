# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The checks of a data definition: a `var` where the constructor of its class may not allocate, a `var` of a parametric interface, a data member with no value that fewer can access than can construct its class, `predicts` on data that is no member of a class or whose type cannot have it. Every definition here is valid, beside each rule of the checks: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

# A `var` of a class whose constructor may allocate: a class with no effect, with `transacts` and with `allocates`, and a class under one
ddf_plain := class{var DdfVar:int = 0, var DdfVarNoValue:int}
ddf_transacts := class<transacts>{var DdfVar:int = 0}
ddf_allocates := class<allocates>{var DdfVar:int = 0, var DdfVarOption:?int = false}
ddf_under_plain := class(ddf_plain){var DdfVarUnder:int = 1}

# Data that is no `var` of a class whose constructor does not allocate
ddf_computes := class<computes>{DdfData:int = 0, DdfNoValue:int}
ddf_reads := class<reads>{DdfData:int = 0}
ddf_under_computes := class<computes>(ddf_computes){DdfDataUnder:int = 1}

# A `var` of the class of a parametric type and of an interface; data that is no `var` of a parametric interface
ddf_param(t:type) := class{var DdfPVar:?t = false, var DdfPVarNoValue:t}
ddf_iface := interface{var DdfIVar:int, var DdfIVarValue:int = 0}
ddf_param_iface(t:type) := interface{DdfPIData:?t = false, DdfPINoValue:t}
ddf_of_iface := class(ddf_iface, ddf_param_iface(int)){}

# A data member with no value that everyone who can construct its class can access: of a public class, of a class with no level, of an interface, of a struct and of a class in a module
ddf_public<public> := class:
    DdfPublic<public>:int
    var DdfVarPublic<public>:int
    DdfPrivateValue<private>:int = 0
    DdfInternalValue<internal>:int = 0
    DdfProtectedValue<protected>:int = 0
    DdfDefaultValue:int = 0
ddf_internal := class:
    DdfDefault:int
    DdfInternal<internal>:int
    DdfPublic<public>:int
ddf_iface_public<public> := interface{DdfIPublic<public>:int, DdfIPrivateValue<private>:int = 0, DdfIDefaultValue:int = 0}
ddf_iface_internal := interface{DdfIDefault:int, DdfIPublic<public>:int}
ddf_struct<public> := struct{DdfSPublic<public>:int, DdfSValue<public>:int = 0}
ddf_module<public> := module:
    ddf_in_module<public> := class{DdfPublic<public>:int, DdfInternalValue<internal>:int = 0}
    ddf_in_module_internal := class{DdfInternal:int}

# A class whose constructor has a level of its own, with members that all who have that level can access
ddf_ctor_internal<public> := class<internal>{DdfInternal<internal>:int, DdfDefault:int, DdfPublic<public>:int}

# `predicts` on a data member of a class, with and with no `var`, of each type such a member can have in a package that is not Epic's, and a member that overrides one
ddf_predicts_enum := enum{DdfOne, DdfTwo}
ddf_predicts := class:
    DdfPredicts<predicts>:int = 0
    var DdfVarPredicts<predicts>:int = 0
    DdfPredictsFloat<predicts>:float = 0.0
    DdfPredictsLogic<predicts>:logic = false
    DdfPredictsOption<predicts>:?int = false
    DdfPredictsEnum<predicts>:ddf_predicts_enum = ddf_predicts_enum.DdfOne
    var DdfPredictsClass<predicts>:?ddf_plain = false
ddf_predicts_under := class(ddf_predicts){DdfPredicts<override>:int = 1}

# Data of a module and of a `module{..}`, with a value
DdfTop:int = 0
DdfTopPublic<public>:int = 0
ddf_data_module := module{DdfInModule<public>:int = 0, DdfInModuleOption:?int = false}
