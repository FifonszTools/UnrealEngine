# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Scoped access levels in rings: a level that is its own level, a level of the module it names and of what uses it. A class, function, module or level that names a level is written after it; data names it in either order

# level own level, as written
slr1a_s<slr1a_s> := scoped{Slr1aM}

Slr1aM := module{}

# level own level, in the other order
Slr1bM := module{}

slr1b_s<slr1b_s> := scoped{Slr1bM}

# module level names module, in the other order
slr2b_s := scoped{Slr2bM}

Slr2bM<slr2b_s> := module{}

# level inside its module, as written
Slr3aM := module:
    slr3a_s<public> := scoped{Slr3aM}
    Slr3aX<slr3a_s>:int = 0
    Slr3aY:int = Slr3aX

# level inside its module, in the other order
Slr3bM := module:
    slr3b_s<public> := scoped{Slr3bM}
    Slr3bX<slr3b_s>:int = 0
    Slr3bY:int = Slr3bX

# constructor level, as written
slr4a_c := class<slr4a_s>{}

slr4a_s := scoped{Slr4aM}

Slr4aM := module:
    Slr4aF():slr4a_c = slr4a_c{}

# constructor level, in the other order
Slr4bM := module:
    Slr4bF():slr4b_c = slr4b_c{}

slr4b_s := scoped{Slr4bM}

slr4b_c := class<slr4b_s>{}

# union level, in the other order
Slr5bM := module:
    Slr5bF():slr5b_u = slr5b_u.Slr5bA(1)

slr5b_s := scoped{Slr5bM}

slr5b_u<slr5b_s> := union{Slr5bA:int, Slr5bB:?slr5b_u}

# level chain, as written
slr6a_s := scoped{Slr6aM}

Slr6aM := module:
    slr6a_t<slr6a_s> := scoped{Slr6aN}

Slr6aN<slr6a_s> := module{}

# modules levels cross, in the other order
slr7b_t := scoped{Slr7bN}

slr7b_s := scoped{Slr7bM}

Slr7bN<slr7b_s> := module{}

Slr7bM<slr7b_t> := module{}

# level as parameter in module, as written
slr8a_s := scoped{Slr8aM}

Slr8aM := module:
    Slr8aF<slr8a_s>(Slr8aX:slr8a_s):int = 0

Slr8aD10G<slr8a_s>(Slr8aX:slr8a_s):int = 0

# level of class and member, in the other order
Slr9bM := module:
    Slr9bF(Slr9bV:slr9b_c):?slr9b_c = Slr9bV.Slr9bX

slr9b_s<slr9b_s> := scoped{Slr9bM}

slr9b_c<slr9b_s> := class:
    Slr9bX<slr9b_s>:?slr9b_c = false

# inline level and using, as written
using{Slr10aA}

Slr10aA := module:
    Slr10aB<public> := module{}

Slr10aF2X<scoped{Slr10aB}>:int = 0

# inline level and using, in the other order
Slr10bF2X<scoped{Slr10bB}>:int = 0

Slr10bA := module:
    Slr10bB<public> := module{}

using{Slr10bA}

# level on method before after, in the other order
Slr11bM := module{}

slr11b_lvl := scoped{Slr11bM}

slr11b_f7c := class:
    Slr11bF<slr11b_lvl>():void = {}
    Slr11bX<slr11b_lvl>:int = 0

# level on union variant class, in the other order
Slr12bM := module:
    Slr12bF():slr12b_ua = slr12b_ua.Slr12bY(slr12b_cc{})

slr12b_s<slr12b_s> := scoped{Slr12bM}

slr12b_cc<slr12b_s> := class<computes>{Slr12bU:?slr12b_ua = false}

slr12b_ua<slr12b_s> := union{Slr12bX:int, Slr12bY:slr12b_cc}
