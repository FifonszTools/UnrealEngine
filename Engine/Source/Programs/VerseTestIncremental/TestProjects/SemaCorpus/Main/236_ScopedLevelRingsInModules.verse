# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Scoped access levels in rings with the module they name, the level written first: a module with the level that has a level of the same module inside it, a class whose constructor has the level with a sub class in the module, and two unions with the level that hold each other inside the module

# level nested in its module with level, as written
lvr1a_r6s := scoped{Lvr1aR6M}

Lvr1aR6M<lvr1a_r6s> := module:
    lvr1a_r6t<lvr1a_r6s> := scoped{Lvr1aR6M}
    Lvr1aR6X<lvr1a_r6t>:int = 0

# constructor level and sub class, as written
lvr2a_r7s := scoped{Lvr2aR7M}

lvr2a_r7c := class<lvr2a_r7s>{}

Lvr2aR7M := module:
    lvr2a_r7d<public> := class(lvr2a_r7c){}
    Lvr2aR7F():lvr2a_r7c = lvr2a_r7d{}

# level of module with union ring, as written
lvr3a_r13s := scoped{Lvr3aR13M}

Lvr3aR13M := module:
    lvr3a_r13u<lvr3a_r13s> := union{Lvr3aX:int, Lvr3aY:?lvr3a_r13v}
    lvr3a_r13v<lvr3a_r13s> := union{Lvr3aZ:float, Lvr3aW:?lvr3a_r13u}

Lvr3aR13D:int = 0
