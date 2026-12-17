# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Attribute classes that are attributes of themselves, of each other, of their members and of what they hold, each program in two orders of its definitions

# attribute on itself, as written
@attribscope_class @arg1a_ca
arg1a_ca := class<computes>(attribute){}

# attribute on itself, in the other order
@attribscope_class @arg1b_ca
arg1b_ca := class<computes>(attribute){}

# attributes on each other, as written
@attribscope_class @arg2a_cb
arg2a_ca := class<computes>(attribute){}

@attribscope_class @arg2a_ca
arg2a_cb := class<computes>(attribute){}

# attributes on each other, in the other order
@attribscope_class @arg2b_ca
arg2b_cb := class<computes>(attribute){}

@attribscope_class @arg2b_cb
arg2b_ca := class<computes>(attribute){}

# attribute on own member, as written
@attribscope_data
arg3a_ca := class<computes>(attribute):
    @arg3a_ca
    Arg3aX:int = 0

# attribute on own member, in the other order
@attribscope_data
arg3b_ca := class<computes>(attribute):
    @arg3b_ca
    Arg3bX:int = 0

# attribute on own super, as written
@attribscope_class @arg4a_cb
arg4a_ca := class<computes>(attribute){}

@attribscope_class
arg4a_cb := class<computes>(arg4a_ca){}

# attribute on own super, in the other order
@attribscope_class
arg4b_cb := class<computes>(arg4b_ca){}

@attribscope_class @arg4b_cb
arg4b_ca := class<computes>(attribute){}

# attribute argument class, as written
@attribscope_class
arg5a_ca := class<computes>(attribute):
    Arg5aV:arg5a_cc = arg5a_cc{}

@arg5a_ca{Arg5aV := arg5a_cc{}}
arg5a_cc := class<computes>{}

# attribute argument class, in the other order
@arg5b_ca{Arg5bV := arg5b_cc{}}
arg5b_cc := class<computes>{}

@attribscope_class
arg5b_ca := class<computes>(attribute):
    Arg5bV:arg5b_cc = arg5b_cc{}

# attribute member of attributed, as written
@attribscope_class @attribscope_data
arg6a_ca := class<computes>(attribute):
    Arg6aV:?arg6a_cc = false

@arg6a_ca
arg6a_cc := class<computes>:
    @arg6a_ca
    Arg6aW:int = 0

# attribute member of attributed, in the other order
@arg6b_ca
arg6b_cc := class<computes>:
    @arg6b_ca
    Arg6bW:int = 0

@attribscope_class @attribscope_data
arg6b_ca := class<computes>(attribute):
    Arg6bV:?arg6b_cc = false

# attribute on union payload class, as written
@attribscope_class
arg7a_ca := class<computes>(attribute):
    Arg7aV:?arg7a_ua = false

arg7a_ua := union{Arg7aX:int, Arg7aY:arg7a_cc}

@arg7a_ca
arg7a_cc := class<computes>{}

# attribute on union payload class, in the other order
@arg7b_ca
arg7b_cc := class<computes>{}

arg7b_ua := union{Arg7bX:int, Arg7bY:arg7b_cc}

@attribscope_class
arg7b_ca := class<computes>(attribute):
    Arg7bV:?arg7b_ua = false

# attribute argument data, as written
@attribscope_data
arg8a_ca := class<computes>(attribute):
    Arg8aN:int = 0

@arg8a_ca{Arg8aN := Arg8aC9B}
Arg8aC9A:int = 1

@arg8a_ca{Arg8aN := Arg8aC9A}
Arg8aC9B:int = 2

# attribute argument data, in the other order
@arg8b_ca{Arg8bN := Arg8bC9A}
Arg8bC9B:int = 2

@arg8b_ca{Arg8bN := Arg8bC9B}
Arg8bC9A:int = 1

@attribscope_data
arg8b_ca := class<computes>(attribute):
    Arg8bN:int = 0

# attribute by alias, as written
@attribscope_class
arg9a_ca := class<computes>(attribute){}

arg9a_al := arg9a_ca

@arg9a_al
arg9a_cc := class{}

# attribute by alias, in the other order
@arg9b_al
arg9b_cc := class{}

arg9b_al := arg9b_ca

@attribscope_class
arg9b_ca := class<computes>(attribute){}

# attribute on level, as written
@attribscope_class
arg10a_ca := class<computes>(attribute){}

@arg10a_ca
arg10a_s := scoped{Arg10aM}

Arg10aM := module{}

# attribute on level, in the other order
Arg10bM := module{}

@arg10b_ca
arg10b_s := scoped{Arg10bM}

@attribscope_class
arg10b_ca := class<computes>(attribute){}
