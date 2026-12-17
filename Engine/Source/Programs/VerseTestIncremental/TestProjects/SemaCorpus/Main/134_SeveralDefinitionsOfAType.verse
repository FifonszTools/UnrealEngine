# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# A name that means a type and aliases of that type, where a type is expected: one type.

sd_a := module:
    sd_t<public> := class<concrete>:
        X<public>:int = 0
sd_b := module:
    sd_t<public> := sd_a.sd_t

# The type and an alias of it, each found through a `using`
sd_c := module:
    using{sd_a}
    using{sd_b}
    F(V:sd_t):int = V.X
    G()<transacts>:sd_t = sd_t{}
    sd_d := class(sd_t){}
    Y:?sd_t = false

# Two aliases of the type
sd_e := module:
    sd_t<public> := sd_a.sd_t
sd_f := module:
    using{sd_b}
    using{sd_e}
    F(V:sd_t):int = V.X
    Y:?sd_t = false
