# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# What the definitions of package Constraint in the file of this name constrain, each unchanged.

# Overloads of a module, used in the bodies of functions with a return type
lu_overloads<public> := module:
    LuTake<public>(X:int):int = X
    LuTake<public>(X:float):float = X
    LuCallsInt<public>():int = LuTake(1)
    LuCallsFloat<public>():float = LuTake(1.5)
    lu_class<public> := class:
        Method<public>():int = LuTake(2)
    LuTwice<public>():int =
        First := LuTake(3)
        First + LuTake(First)

# Through the module, and through a using
LuThroughModule<public>():float = lu_overloads.LuTake(1.5)

lu_user<public> := module:
    using{/incremental.test/SemaCorpus/Main/lu_overloads}
    LuThroughUsing<public>():int = LuTake(4)

# A function with a qualifier
lu_qualified<public> := module:
    (lu_qualified:)LuOne<public>():int = 1
    LuCallsOne<public>():int = LuOne()
    LuCallsOneQualified<public>():int = (lu_qualified:)LuOne()

LuCallsQualified<public>():int = lu_qualified.LuOne()

# A use with a qualifier
LuQualifiedThroughModule<public>():int = lu_qualified.(lu_qualified:)LuOne()
LuQualifiedOverload<public>():float = lu_overloads.(lu_overloads:)LuTake(2.5)
