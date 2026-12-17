# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Unions with a scoped level that hold each other across the two modules the level names, the level written first: two unions, and a parametric union with a class that holds an instance of it

# unions with levels hold each other across modules, as written
ulx1a_q9s := scoped{Ulx1aQ9M, Ulx1aQ9N}

Ulx1aQ9M := module:
    ulx1a_q9u<ulx1a_q9s> := union{Ulx1aA:int, Ulx1aB:?Ulx1aQ9N.ulx1a_q9v}

Ulx1aQ9N := module:
    ulx1a_q9v<ulx1a_q9s> := union{Ulx1aC:float, Ulx1aD:?Ulx1aQ9M.ulx1a_q9u}

# parametric unions with level across modules, as written
ulx2a_q10s := scoped{Ulx2aQ10M, Ulx2aQ10N}

Ulx2aQ10M := module:
    ulx2a_q10p<ulx2a_q10s>(ulx2a_t:type) := union{Ulx2aA:ulx2a_t, Ulx2aB:?Ulx2aQ10N.ulx2a_q10c}

Ulx2aQ10N := module:
    ulx2a_q10c<ulx2a_q10s> := class:
        Ulx2aV<ulx2a_q10s>:?Ulx2aQ10M.ulx2a_q10p(int) = false
