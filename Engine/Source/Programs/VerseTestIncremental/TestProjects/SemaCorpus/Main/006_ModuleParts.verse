# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Modules that `module{..}` definitions make or add to, and names looked up from inside their bodies. Every fact and identifier line `semacompare Main` lists of this file is expected to be `same`.

# Defined in this snippet's module, and used from inside the bodies below
parts_outer_class := class{}
parts_outer_alias := []int

# A module with data, functions, classes and aliases that name each other
PartsBasic := module:
    parts_class := class{}
    parts_enum := enum{One, Two}
    parts_alias := ?parts_class
    parts_alias_alias := parts_alias
    parts_function_type := type{_(:parts_class):parts_enum}
    PartsData:parts_alias = false
    PartsAliasAliasData:parts_alias_alias = false
    PartsEnumData:parts_enum = parts_enum.One
    PartsPublicData<public>:int = 1
    PartsFunction(X:parts_class, Y:parts_alias):parts_enum = parts_enum.One
    PartsOverload(X:int):int = X
    PartsOverload(X:float):float = X

    # A class that is declared after its use
    PartsLater:?parts_later_class = false
    parts_later_class := class{}

    # The module the definition is written in: a definition of its snippet, and one of another snippet
    PartsOuter:?parts_outer_class = false
    PartsOuterAlias:parts_outer_alias = array{}
    PartsOtherSnippet:?step_class = false
    PartsOuterFunction(X:parts_outer_class):parts_outer_alias = array{}

    # This module, and the modules around it, by name
    PartsSelf<scoped{PartsBasic}>:int = 1
    PartsToMain<scoped{Main}>:int = 1
    PartsToSemaCorpus<scoped{SemaCorpus, PartsBasic}>:int = 1

    # The Verse module, which the program uses
    PartsBuiltIn:[]float = array{}

# The module by name, from the snippet it is defined in
PartsBasicByName<scoped{PartsBasic}>:int = 1

# A module in a module: its members see those of the module around it, and those of the snippet's module
PartsNest := module:
    parts_nest_class := class{}
    PartsInner := module:
        parts_inner_class := class{}
        PartsInnerOwn:?parts_inner_class = false
        PartsInnerNest:?parts_nest_class = false
        PartsInnerOuter:?parts_outer_class = false
        PartsInnerFunction(X:parts_inner_class, Y:parts_nest_class):parts_outer_alias = array{}
        PartsInnerScoped<scoped{PartsInner, PartsNest}>:int = 1
    PartsNestToInner<scoped{PartsInner}>:int = 1
    PartsNestOwn:?parts_nest_class = false

# A module that the directory PartsDir makes too: one module, whose members are those of this body and of the directory's snippets
PartsDir := module:
    parts_dir_body_class := class{}
    PartsDirBodyOwn:?parts_dir_body_class = false
    PartsDirBodyToFile:?parts_dir_file_class = false
    PartsDirBodyOverload(X:int):int = X

# That module by name: it is found once
PartsDirByName<scoped{PartsDir}>:int = 1
