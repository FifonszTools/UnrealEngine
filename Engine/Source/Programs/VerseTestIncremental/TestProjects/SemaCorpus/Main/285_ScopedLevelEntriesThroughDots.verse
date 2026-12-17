# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Scoped levels whose entries name modules through dots, a using and a level of their own, in two orders; a union with such a level after its level

# level of nested module through dot, as written
sl1a_r1s := scoped{Sl1aR1M.Sl1aN}

Sl1aR1M := module:
    Sl1aN<public> := module:
        Sl1aV:?int = false

Sl1aR1X<sl1a_r1s>:int = 0

# level of nested module through dot, in the other order
Sl1bR1X<sl1b_r1s>:int = 0

Sl1bR1M := module:
    Sl1bN<public> := module:
        Sl1bV:?int = false

sl1b_r1s := scoped{Sl1bR1M.Sl1bN}

# level in module names sibling module, as written
Sl2aR2M := module:
    Sl2aN := module{}
    sl2a_s<public> := scoped{Sl2aN}
    Sl2aX<sl2a_s>:int = 0

Sl2aR2Y<Sl2aR2M.sl2a_s>:int = 0

# level in module names sibling module, in the other order
Sl2bR2Y<Sl2bR2M.sl2b_s>:int = 0

Sl2bR2M := module:
    Sl2bN := module{}
    sl2b_s<public> := scoped{Sl2bN}
    Sl2bX<sl2b_s>:int = 0

# level in module names sibling through own module, as written
Sl3aR3M := module:
    Sl3aN := module{}
    sl3a_s<public> := scoped{Sl3aR3M.Sl3aN}

Sl3aR3Y<Sl3aR3M.sl3a_s>:int = 0

# level in module names sibling through own module, in the other order
Sl3bR3Y<Sl3bR3M.sl3b_s>:int = 0

Sl3bR3M := module:
    Sl3bN := module{}
    sl3b_s<public> := scoped{Sl3bR3M.Sl3bN}

# entry is module with level of user, as written
Sl4aR4M := module:
    Sl4aN<scoped{Sl4aR4K}> := module{}

Sl4aR4K := module:
    sl4a_s := scoped{Sl4aR4M.Sl4aN}
    Sl4aX<sl4a_s>:int = 0

# entry is module with level of user, in the other order
Sl4bR4K := module:
    sl4b_s := scoped{Sl4bR4M.Sl4bN}
    Sl4bX<sl4b_s>:int = 0

Sl4bR4M := module:
    Sl4bN<scoped{Sl4bR4K}> := module{}

# level written on data through dot, as written
Sl5aR5M := module:
    Sl5aN<public> := module{}

Sl5aR5X<scoped{Sl5aR5M.Sl5aN}>:int = 0

sl5a_r5c := class:
    Sl5aW<scoped{Sl5aR5M.Sl5aN, Sl5aR5M}>:int = 0

# level written on data through dot, in the other order
sl5b_r5c := class:
    Sl5bW<scoped{Sl5bR5M.Sl5bN, Sl5bR5M}>:int = 0

Sl5bR5X<scoped{Sl5bR5M.Sl5bN}>:int = 0

Sl5bR5M := module:
    Sl5bN<public> := module{}

# entry through using, as written
Sl6aR6M := module:
    Sl6aN<public> := module{}

Sl6aR6K := module:
    using{Sl6aR6M}
    sl6a_s := scoped{Sl6aN}
    Sl6aX<sl6a_s>:int = 0
    Sl6aY<scoped{Sl6aN}>:int = 0

# entry through using, in the other order
Sl6bR6K := module:
    using{Sl6bR6M}
    sl6b_s := scoped{Sl6bN}
    Sl6bX<sl6b_s>:int = 0
    Sl6bY<scoped{Sl6bN}>:int = 0

Sl6bR6M := module:
    Sl6bN<public> := module{}

# entry through two dots, as written
sl7a_r7s := scoped{Sl7aR7M.Sl7aN.Sl7aP, Sl7aR7M}

Sl7aR7M := module:
    Sl7aN<public> := module:
        Sl7aP<public> := module{}

Sl7aR7X<sl7a_r7s>:int = 0

# entry through two dots, in the other order
Sl7bR7X<sl7b_r7s>:int = 0

Sl7bR7M := module:
    Sl7bN<public> := module:
        Sl7bP<public> := module{}

sl7b_r7s := scoped{Sl7bR7M.Sl7bN.Sl7bP, Sl7bR7M}

# union with level of nested module, as written
sl8a_r8s := scoped{Sl8aR8M.Sl8aN}

sl8a_r8u<sl8a_r8s> := union{Sl8aA:int, Sl8aB:float}

Sl8aR8M := module:
    Sl8aN<public> := module:
        Sl8aV:?sl8a_r8u = false
