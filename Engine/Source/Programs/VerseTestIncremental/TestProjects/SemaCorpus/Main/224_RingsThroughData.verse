# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Data of a module whose value is a type that leads to the data, written where the data has its type by then. Each program is in a module of its own. Every definition here is valid.

# Data of type type whose value is an alias that names the data
rdt_d10 := module:
    T:type = al
    al := ?T

# Other order
rdt_d12o := module:
    T:type = c
    c := class{M:?T = false}

# Parametric class member names module data of type type written after
rdt_d13 := module:
    c(t:type) := class{N:?T = false}
    T:type = int

# Other order
rdt_d13o := module:
    T:type = int
    c(t:type) := class{N:?T = false}
