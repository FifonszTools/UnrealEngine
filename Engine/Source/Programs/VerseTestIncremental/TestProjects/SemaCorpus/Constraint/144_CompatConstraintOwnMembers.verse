# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# What package Main has of each form here is as it is published: a member that hides an inherited one, overloads through
# a module, a path through a module with a qualifier, the constructor of a struct.

# A data member of a class that inherits a private one of its name: the one the class itself has
cf_base<public> := class:
    Hidden<private>:int = 0

cf_sub<public> := class(cf_base):
    Hidden<public>:int = 1

# The super class in a module, and two classes up
cf_bases<public> := module:
    cf_inner_base<public> := class:
        Hidden<private>:int = 0

cf_inner_sub<public> := class(cf_bases.cf_inner_base):
    Hidden<public>:int = 1

cf_middle<public> := class(cf_base){}

cf_far_sub<public> := class(cf_middle):
    Hidden<public>:int = 2

# Overloads of a module, called through the module
cf_overloads<public> := module:
    CfTake<public>(X:int):int = X
    CfTake<public>(X:float):float = X
    CfOne<public>(X:int):int = X

CfCallsOverload<public>():float = cf_overloads.CfTake(1.5)
CfCallsOne<public>():int = cf_overloads.CfOne(1)

# A module whose definition has a qualifier, named by its path
(Main:)cf_qualified<public> := module:
    (/incremental.test/SemaCorpus/Main/cf_qualified:)CfInPath<public>:int = 3
    cf_in_qualified<public> := class{}

cf_uses_qualified<public> := module:
    using{/incremental.test/SemaCorpus/Main/cf_qualified}
    CfTakesInQualified<public>(X:cf_in_qualified):void = {}

# The constructor of a struct
cf_struct<public> := struct:
    Left<public>:int = 0

cf_internal_struct<public> := struct<internal>:
    Left<public>:int = 0

cf_parametric_struct<public>(t:type) := struct:
    Left<public>:int = 0
