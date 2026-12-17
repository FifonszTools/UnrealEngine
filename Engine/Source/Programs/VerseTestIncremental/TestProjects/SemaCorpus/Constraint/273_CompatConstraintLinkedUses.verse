# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# What package Main has of each form here is as it is published: a use, in a body, of a function that is linked by its
# type or by its qualifier.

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
