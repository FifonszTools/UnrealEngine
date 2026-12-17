# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Maps keyed by a type variable, or by a type made of one, whose bound makes the key comparable.

# A map keyed by a where variable bounded by a unique class
rmk_m5 := module:
    c := class<unique>{}
    F(X:[t]int where t:subtype(c)):void = {}

# The class last
rmk_m5o := module:
    F(X:[t]int where t:subtype(c)):void = {}
    c := class<unique>{}

# A map keyed by a where variable bounded by comparable
rmk_m6 := module:
    F(X:[t]int where t:subtype(comparable)):void = {}

# A map keyed by a tuple with a where variable bounded by comparable
rmk_m8 := module:
    F(X:[tuple(t, int)]int where t:subtype(comparable)):void = {}

# The same bounded by comparable
rmk_m9c := module:
    F(X:t, G:type{_(:[t]int):void} where t:subtype(comparable)):void = {}

# The same bounded by comparable
rmk_m12c := module:
    F(X:t where t:subtype(comparable)):[t]int = map{}

# The key bounded by a second variable bounded by comparable
rmk_m14 := module:
    F(X:[t]int, Y:u where t:subtype(u), u:subtype(comparable)):void = {}

# A map keyed by a where variable bounded by int
rmk_m17 := module:
    F(X:[t]int where t:subtype(int)):void = {}
