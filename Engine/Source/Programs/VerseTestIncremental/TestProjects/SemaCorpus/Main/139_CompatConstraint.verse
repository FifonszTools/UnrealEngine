# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# What package Constraint, whose role gives a compat constraint root, constrains: each definition there has one of its name here.

using{cc_module}

cc_base<public> := class:
    Value<public>:int = 0

# Names of the package, of itself and of each other
cc_class<public> := class(cc_base):
    Other<public>:?cc_base = false
    Method<public>():int = Value

cc_enum<public> := enum{First, Second}

CcData<public>:int = 1
CcFunction<public>(X:int):int = X + CcData
CcUsesOverload<internal>():int = CcOverload(1)

# A name with several definitions in both packages: which of them each constrains takes their types
CcOverload<public>(X:int):int = X
CcOverload<public>(X:float):float = X

cc_module<public> := module:
    CcInner<public>:int = 2
    UsesInner<internal>():int = CcInner
    cc_inner_class<public> := class{}
    UsesOuter<internal>:?cc_base = false

# Through the `using`, and by a path
CcUsesInner<internal>:?cc_inner_class = false
CcUsesPath<internal>:?(/incremental.test/SemaCorpus/Main/cc_module:)cc_inner_class = false
CcUsesEnum<internal>:cc_enum = cc_enum.First

# Names package Main alone defines
CcUsesSourceOnly<internal>():int = CcSourceOnly + CcInner
CcUsesSourceOnlyClass<internal>:?cc_source_only = false

# Defined here alone: package Constraint finds each through the module its module constrains
CcSourceOnly<public>:int = 3
cc_source_only<public> := class{}
