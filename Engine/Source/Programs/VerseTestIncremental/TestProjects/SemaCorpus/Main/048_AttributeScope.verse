# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The checks of a definition's attributes: each attribute is of an attribute class, and its class allows the kind of definition it is on and the place it is written at; `final` is on a member of a class alone. Every definition here is valid, beside each rule of the checks: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`. No parametric type, whose function has no return type: the join and the meet of a pair with one are not handled.

# Each kind of definition, with an access level on its name
as_module<public> := module{}
as_class<public> := class{}
as_struct<public> := struct{}
as_interface<public> := interface{}
as_enum<public> := enum{AsFirst, AsSecond}
as_alias<public> := int
AsImport<public> := import(/Verse.org/Verse)
AsData<public>:int = 0
AsFunction<public>():void = {}

# The specifiers of a class, a struct, an interface and an enumeration, on the macro
as_abstract := class<abstract>{}
as_unique := class<unique>{}
as_castable := class<abstract><castable>{}
as_concrete := class<concrete>{}
as_final := class<final>{}
as_persistable := class<final><persistable>{}
as_concrete_struct := struct<concrete>{}
as_unique_interface := interface<unique>{}
as_open := enum<open>{AsOpen}
as_closed := enum<closed>{AsClosed}
as_macro_level := class<internal>{}

# `final` and `override` on the members of a class and of a struct
as_base := class:
    AsField<final>:int = 0
    AsMethod<final>():void = {}
    AsVirtual():void = {}
    AsVirtualData:int = 0
as_derived := class(as_base):
    AsVirtual<override>():void = {}
    AsVirtualData<override>:int = 1
as_final_struct := struct{AsStructField<final>:int = 0}

# A level on `var`, and one on the name beside it
as_var_holder := class{var<private> AsVar<public>:int = 0}

# Scoped levels: the definition of one, and one on a name
as_scope := module{}
as_level<public> := scoped{as_scope}
AsLevelData<as_level>:int = 0
AsScopedData<scoped{as_scope}>:int = 0
AsScopedFunction<scoped{as_scope}>():void = {}
as_scoped_class<scoped{as_scope}> := class{}
as_scoped_macro := class<scoped{as_scope}>{}

# A level on the name of a function with effects, and on the members of a class and of a `module{..}`
AsEffects<public>()<transacts><decides>:void = {}
as_members := class:
    AsProtected<protected>():void = {}
    AsPrivate<private>:int = 0
as_enum_levels := module{as_inner_enum<public> := enum{AsInner}}
