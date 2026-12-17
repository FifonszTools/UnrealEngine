# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Scoped levels on definitions used in the module the level names, the level first: an alias of a level on data, a level on a function, a class, an enumeration, an interface and a union; and a module with a level used through a using, in two orders

# alias of level on data, as written
lu1a_g2s := scoped{Lu1aG2M}

lu1a_g2t := lu1a_g2s

Lu1aG2M := module:
    Lu1aF():int = Lu1aG2X

Lu1aG2X<lu1a_g2t>:int = 0

# level on function called in module, as written
lu2a_g5s := scoped{Lu2aG5M}

Lu2aG5F<lu2a_g5s>():int = 0

Lu2aG5M := module:
    Lu2aG():int = Lu2aG5F()

# level on class made in module, as written
lu3a_g6s := scoped{Lu3aG6M}

lu3a_g6c<lu3a_g6s> := class<final>{}

Lu3aG6M := module:
    Lu3aMake():lu3a_g6c = lu3a_g6c{}

# level on enumeration used in module, as written
lu4a_g7s := scoped{Lu4aG7M}

lu4a_g7e<lu4a_g7s> := enum{lu4a_x, lu4a_y}

Lu4aG7M := module:
    lu4a_c := class:
        Lu4aV:lu4a_g7e = lu4a_g7e.lu4a_x

# level on interface implemented in module, as written
lu5a_g8s := scoped{Lu5aG8M}

lu5a_g8i<lu5a_g8s> := interface{}

Lu5aG8M := module:
    lu5a_c := class(lu5a_g8i){}

# union with level matched in module, as written
lu6a_g10s := scoped{Lu6aG10M}

lu6a_g10u<lu6a_g10s> := union{Lu6aA:int, Lu6aB:float}

Lu6aG10M := module:
    Lu6aF(Lu6aX:lu6a_g10u):int = case(Lu6aX) { lu6a_g10u.Lu6aA(Lu6aI:int) => Lu6aI; _ => 0 }

# module with level used through using, as written
Lu7aG9M := module:
    Lu7aN<scoped{Lu7aG9K}> := module:
        lu7a_c<public> := class{}

Lu7aG9K := module:
    using{Lu7aG9M.Lu7aN}
    Lu7aW:?lu7a_c = false

# module with level used through using, in the other order
Lu7bG9K := module:
    using{Lu7bG9M.Lu7bN}
    Lu7bW:?lu7b_c = false

Lu7bG9M := module:
    Lu7bN<scoped{Lu7bG9K}> := module:
        lu7b_c<public> := class{}
