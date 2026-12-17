# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Classes and structs whose members name the class itself, through an option, an alias, an array, a map key, a tuple and a function type, each also with the definitions in another order. Each program is in a module of its own. Every definition here is valid.

# Option of itself
rmt_m1 := module:
    c := class{Next:?c = false}

# Alias after
rmt_m2 := module:
    c := class{Next:?al = false}
    al := c

# Alias first
rmt_m2o := module:
    al := c
    c := class{Next:?al = false}

# Alias of option after
rmt_m3 := module:
    c := class{Next:al = false}
    al := ?c

# Alias of option first
rmt_m3o := module:
    al := ?c
    c := class{Next:al = false}

# Array
rmt_m4 := module:
    c := class{Kids:[]c = array{}}

# Map key unique
rmt_m5 := module:
    c := class<unique>{M:[c]int = map{}}

# Map key through alias after
rmt_m5a := module:
    c := class<unique>{M:al = map{}}
    al := [c]int

# Map key through alias first
rmt_m5o := module:
    al := [c]int
    c := class<unique>{M:al = map{}}

# Tuple
rmt_m7 := module:
    c := class{T:?tuple(c, int) = false}

# Function type
rmt_m8 := module:
    c := class{F:?type{_(:c):c} = false}

# Function type alias after
rmt_m8a := module:
    c := class{F:?ft = false}
    ft := type{_(:c):c}

# Function type alias first
rmt_m8o := module:
    ft := type{_(:c):c}
    c := class{F:?ft = false}

# Own type no default
rmt_m9 := module:
    c := class{X:c}

# Two classes each other
rmt_m11 := module:
    a := class{B:?b = false}
    b := class{A:?a = false}

# Two classes each other, other order
rmt_m11o := module:
    b := class{A:?a = false}
    a := class{B:?b = false}

# Two classes in two modules
rmt_m12 := module:
    M1 := module:
        using{M2}
        a<public> := class{B<public>:?b = false}
    M2 := module:
        using{M1}
        b<public> := class{A<public>:?a = false}

# Two classes in two modules, other order
rmt_m12o := module:
    M2 := module:
        using{M1}
        b<public> := class{A<public>:?a = false}
    M1 := module:
        using{M2}
        a<public> := class{B<public>:?b = false}

# Half in a body
rmt_m13 := module:
    a := class{B:?b = false}
    b := class{F():void = { X:?a = false }}

# Type{..} function over the class
rmt_m16 := module:
    c := class{G:type{_(:?c):[]c}}

# Struct and class each other
rmt_m24 := module:
    s := struct{X:?c = false}
    c := class{Y:s = s{}}

# Struct and class each other, other order
rmt_m24o := module:
    c := class{Y:s = s{}}
    s := struct{X:?c = false}
