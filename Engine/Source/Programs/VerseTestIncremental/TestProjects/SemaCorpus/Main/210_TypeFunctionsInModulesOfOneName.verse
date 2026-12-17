# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Functions with no return type in modules that have the same names: what a body names is followed by the modules the name
# can mean a member of, so a definition of the name in another module is no use of the function in its own body

# An alias of the same name in another module names a function of the same name
tfm_alias := module:
    mk(t:type) := ?al
    al := []int
    X:mk(int) = false

tfm_alias_other := module:
    mk(t:type) := ?t
    al := mk(int)
    Y:al = false

# A function of the same name in another module calls a function of the name
tfm_function := module:
    mk(t:type) := ?d
    d := class{}
    X:mk(int) = false

tfm_function_other := module:
    mk():int = 1
    d():int = mk()

# No type variable
tfm_no_variable := module:
    opt() := ?node
    node := class{}
    X:opt() = false

tfm_no_variable_other := module:
    opt() := ?node()
    node() := class{Next:opt() = false}
