# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Archetype instantiation, `c{..}`: of a class and of a struct, in the value of data, in a member's default and in a function body; with no argument and with arguments; a member that has no default, one a class inherits from a class and from an interface, one it overrides, a `var` member; an argument that reads a parameter, a local or a member of `Self`, and one that may fail; a class through its module; an archetype in an archetype, as the argument of a call and as what a member is read of; a subclass where the class is wanted; a class that is unique, final or concrete; a class whose constructor has an effect, in a function that allows it. `semacompare Main` lists no glitch of this file, and every fact, identifier and expression line it lists of it is expected to be `same`.

ar_c := class<computes>:
    A:int = 1
    B:float = 2.0

# A member with no default, which an archetype has to give
ar_n := class<computes>:
    N:int
    M:int = 3

ar_s := struct<computes>:
    X:int = 0
    Y:int

# No argument, arguments in braces, a member that has to be given, a struct
ArEmpty:ar_c = ar_c{}
ArArguments:ar_c = ar_c{A := 2, B := 3.0}
ArRequired:ar_n = ar_n{N := 1}
ArStruct:ar_s = ar_s{Y := 1}

# Arguments on lines of their own
ArLines:ar_c =
    ar_c:
        A := 4
        B := 5.0

# A member that is inherited and an own one; a member that is overridden; a member of an interface
ar_d := class<computes>(ar_c):
    E:int

ar_o := class<computes>(ar_n):
    N<override>:int = 2

ar_i := interface<computes>:
    I:int
    J:int = 1

ar_k := class<computes>(ar_i):
    K:int = 1

ArInherited:ar_d = ar_d{A := 5, E := 6}
ArOverriddenDefault:ar_o = ar_o{}
ArOverridden:ar_o = ar_o{N := 3}
ArInterface:ar_k = ar_k{I := 5}
ArInterfaceBoth:ar_k = ar_k{I := 5, J := 6, K := 7}

# A subclass where the class is wanted
ArSubclass:ar_c = ar_d{E := 1}

# In a function body
ArBody():ar_c = ar_c{A := 7}
ArBodyEmpty():ar_c = ar_c{}
ArBodyStruct():ar_s = ar_s{X := 1, Y := 2}

# In the default of a member of another class
ar_h := class:
    H:ar_c = ar_c{B := 8.0}
    S:ar_s = ar_s{Y := 1}

# A `var` member, and a class whose constructor has an effect, in a function that allows it
ar_v := class:
    var V:int = 0
    W:int = 1

ArVar()<transacts>:ar_v = ar_v{V := 9}
ArTransacts()<transacts>:ar_v = ar_v{W := 2}

ar_a := class<allocates>:
    A:int = 1

ArAllocates()<allocates>:ar_a = ar_a{}

# An argument that reads a parameter, a local and a member of `Self`
ArParameter(P:int):ar_n = ar_n{N := P, M := P}
ArParameterLines(P:int):ar_n =
    ar_n:
        N := P
        M := P
ArLocal(P:int):int =
    L := ar_n{N := P}
    L.N

ar_self := class:
    D:int = 1
    Make():ar_n = ar_n{N := D}
    MakeSelf():ar_n = ar_n{N := Self.D}

# An argument that may fail, in a function that may
ArMayFail()<decides><transacts>:int = 1
ArFails()<decides><transacts>:ar_c = ar_c{A := ArMayFail[]}

# A class through its module
ar_m := module:
    ar_mc<public> := class<computes><public>:
        A<public>:int = 1

ArModule:ar_m.ar_mc = ar_m.ar_mc{A := 2}
ArModuleBody():ar_m.ar_mc = ar_m.ar_mc{}

# An archetype in an archetype, as the argument of a call, and as what a member is read of
ar_outer := class<computes>:
    C:ar_c = ar_c{}

ArNested:ar_outer = ar_outer{C := ar_c{A := 2}}
ArTakes(X:ar_c):int = X.A
ArArgument():int = ArTakes(ar_c{A := 2})
ArMember():int = ar_s{X := 2, Y := 3}.X

# A class that is unique, final or concrete
ar_unique := class<unique><allocates>:
    A:int = 1

ar_final := class<final><computes>:
    A:int = 1

ar_concrete := class<concrete><computes>:
    A:int = 1

ArUnique()<allocates>:ar_unique = ar_unique{}
ArFinal:ar_final = ar_final{A := 2}
ArConcrete:ar_concrete = ar_concrete{}

# An abstract class through a subclass of it
ar_abstract := class<computes><abstract>:
    A:int = 1

ar_derived := class<computes>(ar_abstract){}

ArAbstract:ar_abstract = ar_derived{A := 2}

# A class in the default of a member of a subclass of it
ar_sub := class<computes>(ar_c):
    Base:ar_c = ar_c{}
