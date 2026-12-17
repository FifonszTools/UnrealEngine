# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# A scoped access level on an enumeration, an interface, a struct, a parametric class, a member with an override, a type alias and a method of a class in the payload of a union, used from the module the level names, and a level used outside its modules; the level is written first

# level on enum interface struct, as written
slf1a_m3s := scoped{Slf1aM3M}

slf1a_m3e<slf1a_m3s> := enum{Slf1aA, Slf1aB}

slf1a_m3i<slf1a_m3s> := interface{Slf1aF():int}

slf1a_m3t<slf1a_m3s> := struct{Slf1aX:int = 0}

Slf1aM3M := module:
    Slf1aM3F(Slf1aE:slf1a_m3e, Slf1aS:slf1a_m3t):void = {}
    slf1a_m3c := class(slf1a_m3i){Slf1aF<override>():int = 0}

# level on parametric class, as written
slf2a_m4s := scoped{Slf2aM4M}

slf2a_m4p<slf2a_m4s>(slf2a_t:type) := class{Slf2aV:?slf2a_t = false}

Slf2aM4M := module:
    Slf2aM4X:?slf2a_m4p(int) = false

# level on member and override, as written
slf3a_m5s := scoped{Slf3aM5M}

slf3a_m5b := class{Slf3aD<slf3a_m5s>:int = 0}

Slf3aM5M := module:
    slf3a_m5d<public> := class(slf3a_m5b){Slf3aD<override>:int = 1}
    Slf3aM5F(Slf3aB:slf3a_m5b):int = Slf3aB.Slf3aD

# level on type alias, as written
slf4a_m7s := scoped{Slf4aM7M}

slf4a_m7a<slf4a_m7s> := []int

Slf4aM7M := module:
    Slf4aM7X:slf4a_m7a = array{}

# level on method of union payload class, as written
slf5a_m8s := scoped{Slf5aM8M}

slf5a_m8c := class<computes>{Slf5aF<slf5a_m8s>():?slf5a_m8u = false}

slf5a_m8u := union{Slf5aX:int, Slf5aY:slf5a_m8c}

Slf5aM8M := module:
    Slf5aM8G(Slf5aC:slf5a_m8c):?slf5a_m8u = Slf5aC.Slf5aF()

# level use outside its modules, as written
slf6a_m10s := scoped{Slf6aM10M}

Slf6aM10M := module{}

slf6a_m10c<slf6a_m10s> := class{}

Slf6aM10X:?slf6a_m10c = false
