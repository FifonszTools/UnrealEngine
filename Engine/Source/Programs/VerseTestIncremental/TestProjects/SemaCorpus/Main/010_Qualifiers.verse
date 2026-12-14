# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Names with a qualifier, `(Qualifier:)Name`, and names on the right of a dot, `Context.Name`: in type positions, in the operand of a `using`, in `scoped{..}`, and on the name a definition defines. The modules named are of package Digest (Digest/Digest.digest.verse) and of this file. The data of a class of package Digest is a map, a type no other file has for it. Every fact and identifier line `semacompare Main` lists of this file is expected to be `same`.

# The operand of a `using` with a qualifier: a name found by the walk, a path, a member of a module a `using` above gives, and a dotted name
using{(SemaCorpus:)DigestModule}
using{(/incremental.test/SemaCorpus:)DigestUsing}
using{(DigestModule:)DigestDeep}
using{(SemaCorpus.DigestUsing:)DigestUsingDeep}

# A module of this file by its qualifier, and one as a member of a qualified name
using{(Main:)QualUsed}
using{(SemaCorpus:)Main.QualUsedDotted}
QualUsed := module:
    QualUsedData:int = 1
QualUsedDotted := module:
    QualUsedDottedData:int = 1

qual_class := class{}
qual_enum := enum{QualEnumA, QualEnumB}

# A qualifier that is the name of a module, a dotted name, a path, and a name with a qualifier of its own
QualByName:[int](DigestModule:)digest_inner_class = map{}
QualByDotted:[int](DigestModule.DigestDeep:)digest_deep_class = map{}
QualByPath:[int](/incremental.test/SemaCorpus/DigestUsing:)digest_using_class = map{}
QualByQualified:[int]((SemaCorpus:)DigestModule:)digest_inner_class = map{}

# A built-in definition by the path of the Verse module
QualBuiltIn:(/Verse.org/Verse:)int = 1

# A definition of this module: the root module by path and by name, and the module around it for a definition of package Digest
QualRootByPath:?(/incremental.test/SemaCorpus/Main:)qual_class = false
QualRootByName:?(Main:)qual_class = false
QualRootEnum:?(Main:)qual_enum = false
QualAround:?(SemaCorpus:)digest_struct = false
QualAroundEnum:?(SemaCorpus:)digest_enum = false

# A member of the module on the left of a dot: a chain, a left side with a qualifier, and a name with both a context and a qualifier
QualDotted:[int]DigestModule.digest_inner_class = map{}
QualDottedChain:[int]DigestModule.DigestDeep.digest_deep_class = map{}
QualDottedMain:?SemaCorpus.Main.qual_class = false
QualDottedEnum:?SemaCorpus.digest_enum = false
QualDottedLeft:[int](SemaCorpus:)DigestModule.digest_inner_class = map{}
QualDottedBoth:[int]DigestModule.(DigestModule:)digest_inner_class = map{}

# In a signature: `(local:)` for a type variable and for an explicit type parameter, and a parameter whose name has a qualifier
QualLocal(X:(local:)u where u:type):u = X
QualLocalExplicit(t:type, X:(local:)t):(local:)t = X
QualLocalParam((local:)X:int):int = X
QualSignature(X:(DigestModule:)digest_inner_class):DigestModule.digest_inner_class = X

# What a type alias names
qual_alias := (DigestModule:)digest_inner_class
qual_alias_dotted := DigestModule.DigestDeep.digest_deep_class
QualAliasUse:?(Main:)qual_alias = false

# A definition whose name has the qualifier of its module: found by the name with the qualifier and without it
(Main:)QualDefinedData:int = 1
(Main:)qual_defined_class := class{}
(Main:)qual_defined_enum := enum{QualDefinedA}
(Main:)qual_defined_alias := int
(Main:)QualDefinedFunction(X:int):int = X
QualDefinedQualified:?(Main:)qual_defined_class = false
QualDefinedPlain:?qual_defined_class = false

# The modules of `scoped{..}`: a name with a qualifier and a dotted name, on a definition and as a definition of a level
qual_level := scoped{(SemaCorpus:)Main}
QualScopedQualified<scoped{(SemaCorpus:)Main}>:int = 1
QualScopedDotted<scoped{SemaCorpus.Main}>:int = 1
QualScopedDeep<scoped{DigestModule.DigestDeep}>:int = 1
QualScopedLevel<qual_level>:int = 1

# A module alias as a qualifier and on the left of a dot
QualImport := import(/incremental.test/SemaCorpus/DigestUsing)
QualImportQualifier:[int](QualImport:)digest_using_class = map{}
QualImportDotted:[int]QualImport.digest_using_class = map{}

# In the body of a `module{..}`: the qualifier is found by the walk outwards, and the name in the module it names
QualModule := module:
    qual_inner_class := class{}
    QualInnerOwn:?(QualModule:)qual_inner_class = false
    QualInnerDotted:?QualModule.qual_inner_class = false
    QualInnerRoot:?(Main:)qual_class = false
    (QualModule:)QualInnerDefined:int = 1

    QualNested := module:
        qual_nested_class := class{}
        QualNestedOuter:?(QualModule:)qual_inner_class = false
        QualNestedOwn:?(QualModule.QualNested:)qual_nested_class = false
        QualNestedChain:?QualModule.QualNested.qual_nested_class = false
        QualNestedLocal(X:(local:)u where u:type):(QualModule:)qual_inner_class = qual_inner_class{}
