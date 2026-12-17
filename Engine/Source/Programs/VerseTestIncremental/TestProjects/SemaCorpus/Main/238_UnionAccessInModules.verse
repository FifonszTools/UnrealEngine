# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Unions in a module with access levels narrower than what holds them: a public union that holds an internal union that holds it, and a public parametric union that an internal one holds, each in two orders; and with the level written first, a public union that holds a union with a scoped level, public data typed by a union with a scoped level, and a parametric union with a scoped level that holds itself

# public union holds internal union, as written
Ulm1aW2M := module:
    ulm1a_w2v<public> := union{Ulm1aA:?ulm1a_w2u, Ulm1aB:int}
    ulm1a_w2u<internal> := union{Ulm1aC:?ulm1a_w2v, Ulm1aD:int}

Ulm1aW2D:int = 0

# public union holds internal union, in the other order
Ulm1bW2D:int = 0

Ulm1bW2M := module:
    ulm1b_w2v<public> := union{Ulm1bA:?ulm1b_w2u, Ulm1bB:int}
    ulm1b_w2u<internal> := union{Ulm1bC:?ulm1b_w2v, Ulm1bD:int}

# public on parametric union that holds itself, as written
Ulm2aW6M := module:
    ulm2a_w6p<public>(ulm2a_t:type) := union{Ulm2aA:ulm2a_t, Ulm2aB:?ulm2a_w6p(ulm2a_t)}
    ulm2a_w6q<internal>(ulm2a_t:type) := union{Ulm2aA:ulm2a_t, Ulm2aB:?ulm2a_w6p(ulm2a_t)}

Ulm2aW6D:?Ulm2aW6M.ulm2a_w6p(int) = false

# public on parametric union that holds itself, in the other order
Ulm2bW6D:?Ulm2bW6M.ulm2b_w6p(int) = false

Ulm2bW6M := module:
    ulm2b_w6p<public>(ulm2b_t:type) := union{Ulm2bA:ulm2b_t, Ulm2bB:?ulm2b_w6p(ulm2b_t)}
    ulm2b_w6q<internal>(ulm2b_t:type) := union{Ulm2bA:ulm2b_t, Ulm2bB:?ulm2b_w6p(ulm2b_t)}

# public union holds union with level, as written
ulm3a_w3s := scoped{Ulm3aW3M}

Ulm3aW3M := module:
    ulm3a_w3v<public> := union{Ulm3aA:?ulm3a_w3u, Ulm3aB:int}
    ulm3a_w3u<ulm3a_w3s> := union{Ulm3aC:?ulm3a_w3v, Ulm3aD:int}

Ulm3aW3D:int = 0

# public data of union with level, as written
ulm4a_w4s := scoped{Ulm4aW4M}

Ulm4aW4M := module:
    Ulm4aW4D<public>:?ulm4a_w4u = false
    ulm4a_w4u<ulm4a_w4s> := union{Ulm4aC:?ulm4a_w4u, Ulm4aD:int}

Ulm4aW4E:int = 0

# level on parametric union, as written
ulm5a_w5s := scoped{Ulm5aW5M}

ulm5a_w5p<ulm5a_w5s>(ulm5a_t:type) := union{Ulm5aA:ulm5a_t, Ulm5aB:?ulm5a_w5p(ulm5a_t)}

Ulm5aW5M := module:
    Ulm5aW5D:?ulm5a_w5p(int) = false
