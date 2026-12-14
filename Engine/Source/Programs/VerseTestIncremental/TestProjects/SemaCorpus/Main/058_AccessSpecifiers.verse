# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Access specifiers and `scoped{..}` where the legacy compiler reports nothing of them: one level on each kind of definition, on who can construct a class and on who can write a `var`, plain, qualified and dotted, and `scoped{..}` with modules alone. Every definition here is valid, beside each rule of the checks: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

# The modules the scoped levels name
asp_module := module{asp_inner<public> := module{}}
asp_other := module{}

# One level on each kind of definition of a module: `private` is of a member of a class, and `protected` of one and of who can construct a class
AspPublicData<public>:int = 0
AspInternalData<internal>:int = 0
AspScopedData<scoped{asp_module}>:int = 0
AspPublicFunction<public>():void = {}
AspInternalFunction<internal>():void = {}
AspScopedFunction<scoped{asp_module}>():void = {}
asp_public_class<public> := class{}
asp_internal_class<internal> := class{}
asp_scoped_class<scoped{asp_module}> := class{}
asp_public_struct<public> := struct{}
asp_public_interface<public> := interface{}
asp_public_enum<public> := enum{AspFirst}
asp_internal_enum<internal> := enum{AspFirst}
asp_public_alias<public> := int
asp_internal_alias<internal> := int
asp_public_module<public> := module{}
asp_internal_module<internal> := module{}
asp_public_level<public> := scoped{asp_module}
asp_internal_level<internal> := scoped{asp_module}
AspPublicImport<public> := import(/Verse.org/Verse)
AspInternalImport<internal> := import(/Verse.org/Verse)

# In the body of a `module{..}`
asp_body := module:
    AspBodyData<public>:int = 0
    asp_body_class<internal> := class<protected>{}

# Who can construct: `protected` is a level of a class alone, and a level stands beside any other attribute of the macro
asp_construct_public := class<public>{}
asp_construct_internal := class<internal>{}
asp_construct_protected := class<protected>{}
asp_construct_struct := struct<public>{}
asp_construct_struct_internal := struct<internal>{}
asp_construct_interface := interface<public>{}
asp_construct_interface_internal := interface<internal>{}
asp_construct_abstract := class<protected><abstract>{}
asp_construct_unique := class<internal><unique>{}

# The members of a class and of an interface, at each level
asp_members := class:
    AspPublic<public>:int = 0
    AspProtected<protected>:int = 0
    AspPrivate<private>:int = 0
    AspInternal<internal>:int = 0
    AspScoped<scoped{asp_module}>:int = 0
    AspPublicMethod<public>():void = {}
    AspProtectedMethod<protected>():void = {}
    AspPrivateMethod<private>():void = {}
    AspInternalMethod<internal>():void = {}
    AspScopedMethod<scoped{asp_module}>():void = {}
asp_interface_members := interface:
    AspPublic<public>:int = 0
    AspProtected<protected>:int = 0
    AspPrivate<private>:int = 0
    AspPublicMethod<public>():void
    AspProtectedMethod<protected>():void
    AspPrivateMethod<private>():void = {}

# Who can write a `var`, with and without a level of the data
asp_vars := class:
    var<public> AspVarPublic:int = 0
    var<protected> AspVarProtected:int = 0
    var<private> AspVarPrivate:int = 0
    var<internal> AspVarInternal:int = 0
    var<scoped{asp_module}> AspVarScoped:int = 0
    var<private> AspVarBoth<public>:int = 0
    var<protected> AspVarBothInternal<internal>:int = 0

# A field of a struct says `public` or nothing
asp_struct_fields := struct:
    AspField<public>:int = 0
    AspDefaultField:int = 0

# A qualified specifier
AspQualifiedData<(/Verse.org/Verse:)public>:int = 0
AspQualifiedFunction<(/Verse.org/Verse:)internal>():void = {}
asp_qualified_class<(/Verse.org/Verse:)public> := class<(/Verse.org/Verse:)internal>{}
asp_qualified_members := class:
    AspPrivate<(/Verse.org/Verse:)private>:int = 0
    var<(/Verse.org/Verse:)private> AspVar:int = 0
    AspProtectedMethod<(/Verse.org/Verse:)protected>():void = {}

# A dotted specifier, on data
AspVerse := import(/Verse.org/Verse)
AspDottedData<AspVerse.public>:int = 0
asp_dotted_members := class:
    AspPrivate<AspVerse.private>:int = 0

# `scoped{..}` with one and several modules, by path and by name, and a path that names no module
AspOnePath<scoped{/Verse.org/Verse}>:int = 0
AspTwoPaths<scoped{/Verse.org/Verse, /Verse.org/Simulation}>:int = 0
AspNoModule<scoped{/Nowhere.org/NoSuchModule}>:int = 0
AspTwoNames<scoped{asp_module, asp_other}>:int = 0
AspDottedName<scoped{asp_module.asp_inner}>:int = 0
AspMixed<scoped{asp_module, /Verse.org/Verse, /Nowhere.org/NoSuchModule}>:int = 0
asp_level_one := scoped{asp_module}
asp_level_several := scoped{asp_module, asp_other, /Verse.org/Verse}
asp_level_no_module := scoped{/Nowhere.org/NoSuchModule}
asp_scoped_construct<scoped{asp_module, asp_other}> := class<scoped{asp_other}>{}
AspByLevel<asp_level_several>:int = 0
asp_scoped_members := class:
    AspScoped<scoped{asp_module, asp_other}>:int = 0
    var<scoped{asp_module}> AspVarScoped:int = 0
    AspMemberByLevel<asp_level_one>:int = 0
