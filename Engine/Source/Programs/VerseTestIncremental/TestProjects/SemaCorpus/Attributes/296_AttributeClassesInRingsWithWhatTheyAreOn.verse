# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Attribute classes in rings with what they are on, each program in two orders but the last: an archetype argument that is the data the attribute is on, and other data with the attribute; an attribute class that is its own attribute; an attribute on a module, found through a using of the module beside it; a member default of the attribute class that reads data with the attribute; and, the level first, a level with an attribute whose class has the level

# archetype argument is data the attribute is on, as written
@attribscope_data
ar1a_r1a := class<computes>(attribute):
    Ar1aV<public>:int = 0

@ar1a_r1a{Ar1aV := Ar1aR1K}
Ar1aR1K:int = 0

# archetype argument is data the attribute is on, in the other order
@ar1b_r1a{Ar1bV := Ar1bR1K}
Ar1bR1K:int = 0

@attribscope_data
ar1b_r1a := class<computes>(attribute):
    Ar1bV<public>:int = 0

# archetype argument is other data with the attribute, as written
@attribscope_data
ar2a_r2a := class<computes>(attribute):
    Ar2aV<public>:int = 0

@ar2a_r2a{Ar2aV := Ar2aR2L}
Ar2aR2K:int = 0

@ar2a_r2a{Ar2aV := Ar2aR2K}
Ar2aR2L:int = 0

# archetype argument is other data with the attribute, in the other order
@ar2b_r2a{Ar2bV := Ar2bR2K}
Ar2bR2L:int = 0

@ar2b_r2a{Ar2bV := Ar2bR2L}
Ar2bR2K:int = 0

@attribscope_data
ar2b_r2a := class<computes>(attribute):
    Ar2bV<public>:int = 0

# attribute class is its own attribute, as written
@attribscope_class
@ar3a_r5a
ar3a_r5a := class<computes>(attribute){}

ar3a_r5c := class{}

# attribute class is its own attribute, in the other order
ar3b_r5c := class{}

@attribscope_class
@ar3b_r5a
ar3b_r5a := class<computes>(attribute){}

# attribute on module found through using of sibling, as written
Ar4aR8O := module:
    using{Ar4aR8N}
    @ar4a_a
    Ar4aM := module{}

Ar4aR8N := module:
    @attribscope_module
    ar4a_a<public> := class<computes>(attribute){}

# attribute on module found through using of sibling, in the other order
Ar4bR8N := module:
    @attribscope_module
    ar4b_a<public> := class<computes>(attribute){}

Ar4bR8O := module:
    using{Ar4bR8N}
    @ar4b_a
    Ar4bM := module{}

# attribute class member default reads data with the attribute, as written
@attribscope_data
ar5a_r10a := class<computes>(attribute):
    Ar5aV<public>:int = Ar5aR10K

@ar5a_r10a
Ar5aR10K:int = 0

# attribute class member default reads data with the attribute, in the other order
@ar5b_r10a
Ar5bR10K:int = 0

@attribscope_data
ar5b_r10a := class<computes>(attribute):
    Ar5bV<public>:int = Ar5bR10K

# level has attribute whose class has the level, as written
Ar6aR6M := module{}

@ar6a_r6a
ar6a_r6s := scoped{Ar6aR6M}

@attribscope_scopeddefinition
ar6a_r6a<ar6a_r6s> := class<computes>(attribute){}
