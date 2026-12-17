# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The left side of a definition: each form that can be defined, of a module, of the body of a `module{..}` and of a class, and a qualifier on the name it defines that is what the legacy compiler requires it to be. Nothing here is an error: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

# Of a module: a name, with a specifier, with parameters and effects, an extension method, the context as a tuple type
DlsPlain:int = 1
DlsSpecified<public>:int = 2
DlsFunction():int = 1
DlsFunctionEffects()<transacts>:int = 2
DlsFunctionSpecified<public>(X:int)<computes>:int = X
(X:int).DlsExtension():int = X
(X:int).DlsExtensionArgs(Y:int)<computes>:int = Y
(P:tuple(int, int)).DlsTupleExtension():int = 0
(:tuple()).DlsEmptyTupleExtension():int = 0
dls_class<public> := class{}
dls_struct := struct{}
dls_interface := interface{}
dls_enum := enum{DlsEnumA, DlsEnumB}
dls_alias := int
dls_former := []int
dls_type_macro := type{_():int}
dls_parametric(t:type) := class{}
dls_module := module{DlsInner<public>:int = 1}
dls_import := import(/incremental.test/SemaCorpus/Main/dls_module)

# Of a class, a struct and an interface
dls_members := class:
    DlsMemberPlain:int = 1
    DlsMemberSpecified<public>:int = 2
    var DlsMemberMutable:int = 3
    var<private> DlsMemberMutableSpecified<public>:int = 4
    DlsMethod():int = 1
    DlsMethodEffects()<transacts>:int = 2
    DlsMethodSpecified<public>(X:int)<computes>:int = X
    (X:int).DlsMethodExtension():int = X
dls_struct_members := struct{DlsStructPlain:int = 1, DlsStructSpecified<public>:int = 2}
dls_interface_members := interface{DlsInterfaceMethod():int, DlsInterfacePlain:int = 1}

# A qualifier that is the module the definition is in: by its name, by its path and by a module alias, of each kind of definition
dls_me := import(/incremental.test/SemaCorpus/Main)
(Main:)DlsQualData:int = 1
(/incremental.test/SemaCorpus/Main:)DlsQualPathData:int = 2
(dls_me:)DlsQualAliasData:int = 3
(Main:)DlsQualFunction(X:int):int = X
(X:int).(Main:)DlsQualExtension():int = X
(Main:)dls_qual_class := class{}
(Main:)dls_qual_struct := struct{}
(Main:)dls_qual_interface := interface{}
(Main:)dls_qual_enum := enum{DlsQualA, DlsQualB}
(Main:)dls_qual_alias := int
(Main:)dls_qual_former := []int
(Main:)dls_qual_parametric(t:type) := class{}

# Of a member of the body of a `module{..}` that module: by its name, by a dotted name and by its path
(Main:)dls_qual_module := module:
    (dls_qual_module:)DlsQualInner<public>:int = 1
    (Main.dls_qual_module:)DlsQualDotted:int = 2
    (/incremental.test/SemaCorpus/Main/dls_qual_module:)DlsQualPath:int = 3
    (dls_qual_module:)dls_qual_inner_module := module{}

# A qualifier that is the class of a member, and the enumeration of an enumerator
dls_qual_base := class{(dls_qual_base:)DlsQualX:int = 1, (dls_qual_base:)DlsQualF():int = 1, DlsQualY:int = 2}
dls_qual_derived := class(dls_qual_base){(dls_qual_derived:)DlsQualZ:int = 3}
dls_qual_i := interface{(dls_qual_i:)DlsQualM():int}
dls_qual_s := struct{(dls_qual_s:)DlsQualSX:int = 1}
dls_qual_p(t:type) := class{(dls_qual_p:)DlsQualPX:int = 1}
dls_qual_e := enum{(dls_qual_e:)DlsQualC, DlsQualD}

# A qualifier nothing verifies: of an `import` and of a `scoped{..}`, and of a parameter `(local:)` and a module
(dls_class:)dls_qual_import := import(/incremental.test/SemaCorpus/Main/dls_module)
(dls_class:)dls_qual_scoped := scoped{Main}
DlsQualLocalParam((local:)A:int):int = A
DlsQualModuleParam((Main:)A:int):int = A

# Uses of what is defined above
DlsUseQualData:int = (Main:)DlsQualData
DlsUseQualPathData:int = DlsQualPathData
DlsUseQualAliasData:int = (Main:)DlsQualAliasData
DlsUseQualClass:?dls_qual_class = false
DlsUseQualInner:int = dls_qual_module.DlsQualInner
