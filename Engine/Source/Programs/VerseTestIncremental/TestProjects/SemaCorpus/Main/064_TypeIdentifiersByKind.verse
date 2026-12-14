# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Names in type positions inside classes, structs and interfaces that have, inherit and override members: the type of a member, the types of a signature, a super type, the argument of a type former and of a parametric type, a qualified name, a name on the right of a dot and a specifier. Each lookup walks the scopes of classes with members of which one overrides another, and asks what a class overrides of the name it looks up only. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact, identifier line, `expr` line and digest line it lists of it is expected to be `same`.

TkTypes<public> := module:
    tk_t<public> := class{}
    tk_p<public>(t:type) := class{}
    tk_alias<public> := tk_t
    tk_e<public> := enum{TkOne, TkTwo}
    tk_name<public> := class{}
    tk_found<public> := class{}
    tk_level<public> := scoped{TkTypes}

Tk := module:
    using{TkTypes}

    tk_base := class<abstract>:
        A:int = 0
        B:tk_t
        M():void = {}
        N(X:int):int

    # A class that overrides members and names types of the module in its other members
    tk_sub := class<abstract>(tk_base):
        A<override>:int = 1
        B<override>:tk_t
        M<override>():void = {}
        N<override>(X:int):int
        D:tk_t
        O:?tk_t = false
        Arr:[]tk_alias
        Map:[int]tk_t
        P:tk_p(int)
        E:tk_e
        Tup:tuple(tk_t, int)
        Fn:type{_(:int):tk_t}
        F(X:tk_t, Y:[]tk_alias):tk_t
        G(X:tk_p(tk_t)):void = {}
        H(X:t where t:type):t
        S(X:subtype(tk_t)):void
        C(X:castable_subtype(tk_t)):void
        K(X:concrete_subtype(tk_t)):void
        R(X:type{_X:int where 0 <= _X, _X < 8}):void = {}
        Q(X:(TkTypes:)tk_t, Y:TkTypes.tk_t):void = {}
        V<public>(X:int)<transacts>:void = {}
        var<private> W<public>:int = 0

    # A class that inherits the members that override
    tk_inh := class<abstract>(tk_sub):
        D2:tk_t
        O2:?tk_alias = false
        F2(X:tk_t, Y:tk_p(int)):tk_t
        H2(X:t where t:subtype(tk_t)):t
        Q2(X:(TkTypes:)tk_alias):void = {}

    # Interfaces, and a class that overrides their members
    tk_i := interface:
        A:int
        M():void

    tk_j := interface(tk_i):
        D:tk_t
        F(X:tk_t):tk_t
        S(X:subtype(tk_t)):void

    tk_impl := class<abstract>(tk_j):
        A<override>:int = 0
        M<override>():void = {}
        D<override>:tk_t
        F<override>(X:tk_t):tk_t
        D3:tk_alias
        G3(X:[]tk_t):void = {}

    tk_s := struct:
        A:int = 0
        D:tk_e = tk_e.TkOne

# Names a member of the class has too, meant of another module by a path: the name on the right of a dot is not looked up from the class
TkUse := module:
    tk_nb := class<abstract>:
        tk_name:int = 0
        tk_p():void = {}
        tk_level:int = 0

    tk_ns := class<abstract>(tk_nb):
        tk_name<override>:int = 1
        tk_p<override>():void = {}
        tk_level<override>:int = 1
        tk_found:int = 0
        D:TkTypes.tk_name
        D2:TkTypes.tk_found
        P:TkTypes.tk_p(logic)
        F(X:TkTypes.tk_name, Y:TkTypes.tk_found):TkTypes.tk_p(TkTypes.tk_name)
        L<TkTypes.tk_level>:int = 0
