# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Instances of a parametric class whose arguments differ in what the legacy compiler calls their flags, `castable` and `concrete`: `semacompare Main` relates each function with the next one, and each data definition with the next one, as in `024_TypeRelations.verse`. The queries relate two instances of one class by the members of the class alone, each with its variance. The legacy compiler also requires the flags of an argument of the one instance of the argument of the other, so it says no for some pairs the queries say yes for, and its answer for a class with an attribute, or one that is concrete only through an override, depends on when it asks. Those lines are `expected`, with the reason `flags of an instance's argument`, and are counted on the `relations:` line. Whether the parameters of two functions are distinct is not handled where one of two instances of one class with other arguments is a subtype of the other by the queries (`instances of one parametric class`): the legacy compiler's subtype test reads the flags too, and may say no and distinct there. Two instances neither of which is a subtype of the other are distinct for both. Every other fact `semacompare Main` lists of this file is expected to be `same`. The order of the definitions is what is compared, so a definition is only ever added at the end of the file. No two data definitions here have one type with an instance in it: the legacy compiler makes a type of each use, and `type identity` would differ.

# The arguments: a concrete class, a subclass that is not concrete, one that is, subclasses with `<final>`, `<unique>`, `<castable>` and `<concrete>`, a class that is concrete only through an override, and a class that is not related
zf_c := class{V:int = 0}
zf_d := class(zf_c){W:int}
zf_e := class(zf_c){}
zf_f := class<final>(zf_c){}
zf_u := class<unique>(zf_c){}
zf_k := class<castable>(zf_c){}
zf_n := class<concrete>(zf_c){}
zf_ob := class(zf_c){W:int}
zf_o := class(zf_ob){W<override>:int = 0}
zf_g := class{V:int = 0}

# A member that only reads the argument, one that only takes it, and a `var` member
zf_read(t:type) := class{R:?t = false}
zf_take(t:type) := class{Take(X:t):void = {}}
zf_var(t:type) := class{var W:?t = false}

# Overrides through instances, where the legacy compiler links too: the argument of the overriding member is a concrete subclass with no attribute
zf_h := class{A:[]zf_read(zf_c) = array{}, B:[]zf_take(zf_e) = array{}, G():[]zf_read(zf_c) = array{}, P(X:[]zf_take(zf_c)):void = {}}
zf_i := class(zf_h){A<override>:[]zf_read(zf_e) = array{}, B<override>:[]zf_take(zf_c) = array{}, G<override>():[]zf_read(zf_e) = array{}, P<override>(X:[]zf_take(zf_e)):void = {}}

# A member that only reads the argument
ZfF1(X:zf_read(zf_c)):zf_read(zf_c) = X
ZfF2(X:zf_read(zf_d)):zf_read(zf_d) = X
ZfF3(X:zf_read(zf_e)):zf_read(zf_e) = X
ZfF4(X:zf_read(zf_c)):zf_read(zf_c) = X
ZfF5(X:zf_read(zf_f)):zf_read(zf_f) = X
ZfF6(X:zf_read(zf_c)):zf_read(zf_c) = X
ZfF7(X:zf_read(zf_u)):zf_read(zf_u) = X
ZfF8(X:zf_read(zf_c)):zf_read(zf_c) = X
ZfF9(X:zf_read(zf_k)):zf_read(zf_k) = X
ZfF10(X:zf_read(zf_c)):zf_read(zf_c) = X
ZfF11(X:zf_read(zf_n)):zf_read(zf_n) = X
ZfF12(X:zf_read(zf_c)):zf_read(zf_c) = X
ZfF13(X:zf_read(zf_o)):zf_read(zf_o) = X
ZfF14(X:zf_read(zf_d)):zf_read(zf_d) = X
ZfF15(X:zf_read(zf_o)):zf_read(zf_o) = X
ZfF16(X:zf_read(zf_ob)):zf_read(zf_ob) = X
ZfF17(X:zf_read(zf_g)):zf_read(zf_g) = X
ZfF18(X:zf_read(zf_c)):zf_read(zf_c) = X

# A member that only takes the argument
ZfF19(X:zf_take(zf_c)):zf_take(zf_c) = X
ZfF20(X:zf_take(zf_d)):zf_take(zf_d) = X
ZfF21(X:zf_take(zf_e)):zf_take(zf_e) = X
ZfF22(X:zf_take(zf_c)):zf_take(zf_c) = X
ZfF23(X:zf_take(zf_f)):zf_take(zf_f) = X
ZfF24(X:zf_take(zf_c)):zf_take(zf_c) = X
ZfF25(X:zf_take(zf_u)):zf_take(zf_u) = X
ZfF26(X:zf_take(zf_c)):zf_take(zf_c) = X
ZfF27(X:zf_take(zf_k)):zf_take(zf_k) = X
ZfF28(X:zf_take(zf_c)):zf_take(zf_c) = X
ZfF29(X:zf_take(zf_n)):zf_take(zf_n) = X
ZfF30(X:zf_take(zf_c)):zf_take(zf_c) = X
ZfF31(X:zf_take(zf_o)):zf_take(zf_o) = X
ZfF32(X:zf_take(zf_d)):zf_take(zf_d) = X
ZfF33(X:zf_take(zf_o)):zf_take(zf_o) = X
ZfF34(X:zf_take(zf_ob)):zf_take(zf_ob) = X
ZfF35(X:zf_take(zf_g)):zf_take(zf_g) = X
ZfF36(X:zf_take(zf_c)):zf_take(zf_c) = X

# A `var` member, which reads and takes the argument
ZfF37(X:zf_var(zf_c)):zf_var(zf_c) = X
ZfF38(X:zf_var(zf_d)):zf_var(zf_d) = X
ZfF39(X:zf_var(zf_e)):zf_var(zf_e) = X
ZfF40(X:zf_var(zf_c)):zf_var(zf_c) = X
ZfF41(X:zf_var(zf_f)):zf_var(zf_f) = X
ZfF42(X:zf_var(zf_c)):zf_var(zf_c) = X
ZfF43(X:zf_var(zf_u)):zf_var(zf_u) = X
ZfF44(X:zf_var(zf_c)):zf_var(zf_c) = X
ZfF45(X:zf_var(zf_k)):zf_var(zf_k) = X
ZfF46(X:zf_var(zf_c)):zf_var(zf_c) = X
ZfF47(X:zf_var(zf_n)):zf_var(zf_n) = X
ZfF48(X:zf_var(zf_c)):zf_var(zf_c) = X
ZfF49(X:zf_var(zf_o)):zf_var(zf_o) = X
ZfF50(X:zf_var(zf_d)):zf_var(zf_d) = X
ZfF51(X:zf_var(zf_o)):zf_var(zf_o) = X
ZfF52(X:zf_var(zf_ob)):zf_var(zf_ob) = X
ZfF53(X:zf_var(zf_g)):zf_var(zf_g) = X
ZfF54(X:zf_var(zf_c)):zf_var(zf_c) = X

# An instance in the argument of an instance
ZfF55(X:zf_read(zf_read(zf_c))):zf_read(zf_read(zf_c)) = X
ZfF56(X:zf_read(zf_read(zf_d))):zf_read(zf_read(zf_d)) = X
ZfF57(X:zf_read(zf_read(zf_e))):zf_read(zf_read(zf_e)) = X
ZfF58(X:zf_take(zf_take(zf_c))):zf_take(zf_take(zf_c)) = X
ZfF59(X:zf_take(zf_take(zf_d))):zf_take(zf_take(zf_d)) = X
ZfF60(X:zf_take(zf_take(zf_e))):zf_take(zf_take(zf_e)) = X
ZfF61(X:zf_read(zf_take(zf_c))):zf_read(zf_take(zf_c)) = X
ZfF62(X:zf_read(zf_take(zf_d))):zf_read(zf_take(zf_d)) = X
ZfF63(X:zf_take(zf_read(zf_c))):zf_take(zf_read(zf_c)) = X
ZfF64(X:zf_take(zf_read(zf_d))):zf_take(zf_read(zf_d)) = X
ZfF65(X:zf_var(zf_read(zf_c))):zf_var(zf_read(zf_c)) = X
ZfF66(X:zf_var(zf_read(zf_d))):zf_var(zf_read(zf_d)) = X
ZfF67(X:zf_var(zf_read(zf_e))):zf_var(zf_read(zf_e)) = X

# Instances under an option, an array, a tuple and a map, and in the parameter and the result of a function type
ZfF68(X:?zf_read(zf_c)):?zf_read(zf_c) = X
ZfF69(X:?zf_read(zf_d)):?zf_read(zf_d) = X
ZfF70(X:[]zf_take(zf_c)):[]zf_take(zf_c) = X
ZfF71(X:[]zf_take(zf_d)):[]zf_take(zf_d) = X
ZfF72(X:tuple(zf_var(zf_c), int)):tuple(zf_var(zf_c), int) = X
ZfF73(X:tuple(zf_var(zf_e), int)):tuple(zf_var(zf_e), int) = X
ZfF74(X:[int]zf_read(zf_c)):[int]zf_read(zf_c) = X
ZfF75(X:[int]zf_read(zf_k)):[int]zf_read(zf_k) = X
ZfF76(X:zf_read(zf_c)->int):zf_read(zf_c)->int = X
ZfF77(X:zf_read(zf_d)->int):zf_read(zf_d)->int = X
ZfF78(X:int->zf_take(zf_c)):int->zf_take(zf_c) = X
ZfF79(X:int->zf_take(zf_d)):int->zf_take(zf_d) = X
ZfF80(X:zf_read(zf_c)->zf_read(zf_d)):zf_read(zf_c)->zf_read(zf_d) = X
ZfF81(X:zf_read(zf_d)->zf_read(zf_c)):zf_read(zf_d)->zf_read(zf_c) = X

# A function that returns an instance with a member that only reads the argument
ZfF82(X:int):?zf_read(zf_c) = false
ZfF83(X:int):?zf_read(zf_d) = false
ZfF84(X:int):?zf_read(zf_e) = false
ZfF85(X:int):?zf_read(zf_c) = false
ZfF86(X:int):?zf_read(zf_f) = false
ZfF87(X:int):?zf_read(zf_c) = false
ZfF88(X:int):?zf_read(zf_u) = false
ZfF89(X:int):?zf_read(zf_c) = false
ZfF90(X:int):?zf_read(zf_k) = false
ZfF91(X:int):?zf_read(zf_c) = false
ZfF92(X:int):?zf_read(zf_n) = false
ZfF93(X:int):?zf_read(zf_c) = false
ZfF94(X:int):?zf_read(zf_o) = false
ZfF95(X:int):?zf_read(zf_d) = false
ZfF96(X:int):?zf_read(zf_o) = false
ZfF97(X:int):?zf_read(zf_ob) = false
ZfF98(X:int):?zf_read(zf_g) = false
ZfF99(X:int):?zf_read(zf_c) = false

# With a member that only takes it
ZfF100(X:int):?zf_take(zf_c) = false
ZfF101(X:int):?zf_take(zf_d) = false
ZfF102(X:int):?zf_take(zf_e) = false
ZfF103(X:int):?zf_take(zf_c) = false
ZfF104(X:int):?zf_take(zf_f) = false
ZfF105(X:int):?zf_take(zf_c) = false
ZfF106(X:int):?zf_take(zf_u) = false
ZfF107(X:int):?zf_take(zf_c) = false
ZfF108(X:int):?zf_take(zf_k) = false
ZfF109(X:int):?zf_take(zf_c) = false
ZfF110(X:int):?zf_take(zf_n) = false
ZfF111(X:int):?zf_take(zf_c) = false
ZfF112(X:int):?zf_take(zf_o) = false
ZfF113(X:int):?zf_take(zf_d) = false
ZfF114(X:int):?zf_take(zf_o) = false
ZfF115(X:int):?zf_take(zf_ob) = false
ZfF116(X:int):?zf_take(zf_g) = false
ZfF117(X:int):?zf_take(zf_c) = false

# With a `var` member
ZfF118(X:int):?zf_var(zf_c) = false
ZfF119(X:int):?zf_var(zf_d) = false
ZfF120(X:int):?zf_var(zf_e) = false
ZfF121(X:int):?zf_var(zf_c) = false
ZfF122(X:int):?zf_var(zf_f) = false
ZfF123(X:int):?zf_var(zf_c) = false
ZfF124(X:int):?zf_var(zf_u) = false
ZfF125(X:int):?zf_var(zf_c) = false
ZfF126(X:int):?zf_var(zf_k) = false
ZfF127(X:int):?zf_var(zf_c) = false
ZfF128(X:int):?zf_var(zf_n) = false
ZfF129(X:int):?zf_var(zf_c) = false
ZfF130(X:int):?zf_var(zf_o) = false
ZfF131(X:int):?zf_var(zf_d) = false
ZfF132(X:int):?zf_var(zf_o) = false
ZfF133(X:int):?zf_var(zf_ob) = false
ZfF134(X:int):?zf_var(zf_g) = false
ZfF135(X:int):?zf_var(zf_c) = false

# Data definitions in pairs: an instance of the concrete class, then one of a class below it, each pair under another type so that no two definitions have one type
ZfD1:?zf_read(zf_c) = false
ZfD2:?zf_read(zf_d) = false
ZfD3:??zf_read(zf_c) = false
ZfD4:??zf_read(zf_e) = false
ZfD5:?[]zf_read(zf_c) = false
ZfD6:?[]zf_read(zf_f) = false
ZfD7:?[int]zf_read(zf_c) = false
ZfD8:?[int]zf_read(zf_u) = false
ZfD9:?tuple(zf_read(zf_c), int) = false
ZfD10:?tuple(zf_read(zf_k), int) = false
ZfD11:?tuple(int, zf_read(zf_c)) = false
ZfD12:?tuple(int, zf_read(zf_n)) = false
ZfD13:?[][]zf_read(zf_c) = false
ZfD14:?[][]zf_read(zf_o) = false
ZfD15:?[]?zf_read(zf_ob) = false
ZfD16:?[]?zf_read(zf_o) = false
ZfD17:?zf_take(zf_c) = false
ZfD18:?zf_take(zf_d) = false
ZfD19:??zf_take(zf_c) = false
ZfD20:??zf_take(zf_e) = false
ZfD21:?[]zf_take(zf_c) = false
ZfD22:?[]zf_take(zf_f) = false
ZfD23:?[int]zf_take(zf_c) = false
ZfD24:?[int]zf_take(zf_u) = false
ZfD25:?tuple(zf_take(zf_c), int) = false
ZfD26:?tuple(zf_take(zf_k), int) = false
ZfD27:?tuple(int, zf_take(zf_c)) = false
ZfD28:?tuple(int, zf_take(zf_n)) = false
ZfD29:?[][]zf_take(zf_c) = false
ZfD30:?[][]zf_take(zf_o) = false
ZfD31:?[]?zf_take(zf_ob) = false
ZfD32:?[]?zf_take(zf_o) = false
ZfD33:?zf_var(zf_c) = false
ZfD34:?zf_var(zf_d) = false
ZfD35:??zf_var(zf_c) = false
ZfD36:??zf_var(zf_e) = false
ZfD37:?[]zf_var(zf_c) = false
ZfD38:?[]zf_var(zf_f) = false
ZfD39:?[int]zf_var(zf_c) = false
ZfD40:?[int]zf_var(zf_u) = false
ZfD41:?tuple(zf_var(zf_c), int) = false
ZfD42:?tuple(zf_var(zf_k), int) = false
ZfD43:?tuple(int, zf_var(zf_c)) = false
ZfD44:?tuple(int, zf_var(zf_n)) = false
ZfD45:?[][]zf_var(zf_c) = false
ZfD46:?[][]zf_var(zf_o) = false
ZfD47:?[]?zf_var(zf_ob) = false
ZfD48:?[]?zf_var(zf_o) = false
ZfD49:?zf_read(zf_read(zf_c)) = false
ZfD50:?zf_read(zf_read(zf_d)) = false
ZfD51:?zf_take(zf_take(zf_c)) = false
ZfD52:?zf_take(zf_take(zf_d)) = false
ZfD53:?zf_var(zf_var(zf_c)) = false
ZfD54:?zf_var(zf_var(zf_e)) = false

# Functions whose parameters are instances of one class, or of one interface, with the same arguments, where whether the parameters are distinct is answered: the instance twice, a class that inherits from the instance, the interface `zi_ifc` of `035_Instances.verse`, the instance in a tuple, and in the argument of an instance
zf_below := class(zf_read(zf_f)){}
ZfP1(X:int):void = {}
ZfP2(X:zf_read(zf_f)):void = {}
ZfP3(X:zf_read(zf_f)):void = {}
ZfP4(X:zf_below):void = {}
ZfP5(X:zf_read(zf_f)):void = {}
ZfP6(X:zi_ifc(zf_c)):void = {}
ZfP7(X:zi_ifc(zf_c)):void = {}
ZfP8(X:zf_read(zf_f), Y:int):void = {}
ZfP9(X:zf_read(zf_f), Y:float):void = {}
ZfP10(X:zf_read(zf_read(zf_f))):void = {}
ZfP11(X:zf_read(zf_read(zf_f))):void = {}
ZfP12(X:int):void = {}

# The same with other arguments, where it is answered all the same: a tuple with another part that is distinct, and two instances neither of which is a subtype of the other
ZfP13(X:zf_read(zf_c), Y:int):void = {}
ZfP14(X:zf_read(zf_f), Y:float):void = {}
ZfP15(X:zf_read(zf_g)):void = {}
ZfP16(X:zf_read(zf_c)):void = {}
ZfP17(X:int):void = {}
