# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# What the digest generator reads of a definition that takes no expression analysis. Every fact and identifier line `semacompare Main` lists of this file is expected to be `same`. Its name sorts after those of the files before it, as that of `015_WithEachAccessLevel.verse`.

# The modules of a scoped level, by path: one, two in the order written, one written twice, which is kept once, and one by name
ZdfInner := module:
    ZdfInnerData<public>:int = 1

zdf_level_one<public> := scoped{/incremental.test/SemaCorpus/Main}
zdf_level_two<public> := scoped{/incremental.test/SemaCorpus/Main/ZdfInner, /incremental.test/SemaCorpus/Main}
zdf_level_twice := scoped{/incremental.test/SemaCorpus/Main, /incremental.test/SemaCorpus/Main}
zdf_level_by_name<internal> := scoped{ZdfInner}
zdf_level_by_name_and_path := scoped{ZdfInner, /incremental.test/SemaCorpus/Main/ZdfInner, /incremental.test/SemaCorpus}

# The modules of the level of a definition: `scoped{..}` and a scoped level by name on data, `scoped{..}` on a function, a class and a type alias, and on the members of a class
ZdfScopedData<scoped{/incremental.test/SemaCorpus/Main, /incremental.test/SemaCorpus/Main/ZdfInner}>:int = 1
ZdfScopedTwiceData<scoped{ZdfInner, /incremental.test/SemaCorpus/Main/ZdfInner}>:int = 1
ZdfNamedData<zdf_level_two>:int = 1
ZdfNamedTwiceData<zdf_level_twice>:int = 1
ZdfScopedFunction<scoped{ZdfInner, /incremental.test/SemaCorpus/Main}>():int = 1
zdf_scoped_class<scoped{ZdfInner}> := class:
    ZdfScopedMember<scoped{/incremental.test/SemaCorpus/Main/ZdfInner, /incremental.test/SemaCorpus/Main}>:int = 0
    ZdfNamedMember<zdf_level_two>:int = 0
    ZdfScopedMethod<scoped{ZdfInner}>():void = {}
zdf_scoped_alias<scoped{/incremental.test/SemaCorpus/Main}> := []int

# Which of class, struct and interface a definition is, and the same of a parametric type, whose definition is a function. An enumeration has no such line.
zdf_kind_class<public> := class{}
zdf_kind_struct<public> := struct{}
zdf_kind_interface<public> := interface{}
zdf_kind_enum<public> := enum{ZdfKindFirst, ZdfKindSecond}
zdf_kind_parametric_class<public>(t:type) := class:
    ZdfKindValue<public>:t
zdf_kind_parametric_struct<public>(t:type) := struct:
    ZdfKindField<public>:t
zdf_kind_parametric_interface<public>(t:type) := interface{}
zdf_kind_class_in_class := class(zdf_kind_class, zdf_kind_interface){}

# The type an alias names: a built-in type, a type formed of one, a class, an interface, an enumeration, another alias, and an alias that is used above its definition
zdf_alias_of_int<public> := int
zdf_alias_of_array<public> := []int
zdf_alias_of_map := [string]?float
zdf_alias_of_class<public> := zdf_kind_class
zdf_alias_of_struct := zdf_kind_struct
zdf_alias_of_interface := zdf_kind_interface
zdf_alias_of_enum := zdf_kind_enum
zdf_alias_of_alias<public> := zdf_alias_of_array
zdf_alias_of_later := zdf_alias_later
zdf_alias_later := tuple(int, zdf_alias_of_class)
ZdfUsesAlias<public>:zdf_alias_of_alias = array{}

# The module an import names: a module of this file, one of another file and a module of another package
ZdfImportInner<public> := import(/incremental.test/SemaCorpus/Main/ZdfInner)
ZdfImportMain := import(/incremental.test/SemaCorpus/Main)
ZdfImportVerse<internal> := import(/Verse.org/Verse)

# A value or a body, which the digest writes as `= external{}`: data and functions of a module, which have one in code with no error, and the function of a parametric type
ZdfHasDefault<public>:int = 1
ZdfHasDefaultOfType<internal>:[]zdf_kind_class = array{}
ZdfHasBody<public>():void = {}
ZdfHasBodyAndDefaultParameter<public>(X:int, ?Y:int = 2):int = 3
ZdfHasBodyModule := module:
    ZdfHasDefaultInModule<public>:float = 1.0
    ZdfHasBodyInModule<public>():int = 1

# The definitions of a module, each by its kind and name, sorted by name: one of each kind, two functions of one name, an extension method, and a module with nothing in it
ZdfMembers<public> := module:
    ZdfMembersData<public>:int = 1
    ZdfMembersFunction<public>():int = 1
    ZdfMembersOverload<public>(X:int):int = 1
    ZdfMembersOverload<public>(X:float):int = 1
    (X:int).ZdfMembersExtension<public>():int = 1
    zdf_members_class<public> := class{}
    zdf_members_struct<public> := struct{}
    zdf_members_interface<public> := interface{}
    zdf_members_enum<public> := enum{ZdfMembersFirst}
    zdf_members_parametric<public>(t:type) := class{}
    zdf_members_alias<public> := int
    zdf_members_level<public> := scoped{/incremental.test/SemaCorpus/Main}
    ZdfMembersImport<public> := import(/incremental.test/SemaCorpus/Main/ZdfInner)
    ZdfMembersSubmodule<public> := module:
        ZdfMembersInner<public>:int = 1
    ZdfMembersEmpty := module{}

# The paths of `scoped{..}` that name no module of the program, which is no error: kept as written after the modules, each once. A path that names a class is one too. On a level, on data, a function and a class, by `scoped{..}` and by the name of a level, and on the members of a class
zdf_level_elsewhere<public> := scoped{/elsewhere.test/NotInThisProgram}
zdf_level_mixed<public> := scoped{/elsewhere.test/NotInThisProgram, /incremental.test/SemaCorpus/Main, /elsewhere.test/Other, /elsewhere.test/NotInThisProgram}
zdf_class_for_path := class{}
zdf_level_of_class := scoped{/incremental.test/SemaCorpus/Main/zdf_class_for_path}
ZdfElsewhereData<scoped{/elsewhere.test/NotInThisProgram}>:int = 1
ZdfMixedData<scoped{/elsewhere.test/Other, ZdfInner}>:int = 1
ZdfNamedElsewhereData<zdf_level_elsewhere>:int = 1
ZdfNamedMixedData<zdf_level_mixed>:int = 1
ZdfElsewhereFunction<scoped{/elsewhere.test/Other}>():void = {}
zdf_elsewhere_class<scoped{/elsewhere.test/NotInThisProgram}> := class:
    ZdfElsewhereMember<zdf_level_elsewhere>:int = 0
    ZdfMixedMember<zdf_level_mixed>:int = 0
    ZdfElsewhereMethod<scoped{/elsewhere.test/Other, /incremental.test/SemaCorpus/Main}>():void = {}
