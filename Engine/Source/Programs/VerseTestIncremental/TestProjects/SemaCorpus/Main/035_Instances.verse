# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Instances of parametric classes, structs and interfaces: `semacompare Main` relates each function with the next one, and each data definition with the next one, as in `024_TypeRelations.verse`. Two instances of one class are related member by member, with the instance's arguments for the type variables, and then super type by super type; a class is related to an instance through the instances it inherits from. The order of the definitions is what is compared, so a definition is only ever added at the end of the file. No two data definitions here have one instance in their type: the legacy compiler makes a type of each use, and `type identity` would differ. Every fact `semacompare Main` lists of this file is expected to be `same`; the relations that are `not handled` are counted on the `relations:` line: a join the legacy compiler makes a flow type for, and pairs where the argument of an instance is a flow type that requires what the other's argument lacks.

zi_c := class{V:int = 0}
zi_d := class(zi_c){}
zi_e := class(zi_c){W:int}
zi_s := struct{V:int = 0}
zi_ifc(t:type) := interface{Get():?t = false}
zi_base(t:type) := class{B:?t = false}
zi_mid(t:type) := class(zi_base(t)){M:[]t = array{}}
zi_leaf(t:type) := class(zi_mid(?t), zi_ifc(t)){Extra:int = 0}
zi_two(t:type, u:type) := class(zi_base(u)){P:?t = false, Q:[int]u = map{}}
zi_fn(t:type) := class{F(X:t):t = X, G:?(t->int) = false, var W:?t = false}
zi_st(t:type) := struct{S:?t = false}
zi_one(t:type) := struct{S:t}
zi_deep(t:type) := class{D:?zi_base(?t) = false, E:[]zi_st(t) = array{}}
zi_plain := class(zi_base(zi_c)){}
zi_plain_mid := class(zi_mid(zi_d)){}
zi_alias := zi_base(zi_c)

# The members: an argument that is a class, one below it, and types that are not related
ZiF1(X:zi_base(zi_c)):zi_base(zi_c) = X
ZiF2(X:zi_base(zi_d)):zi_base(zi_d) = X
ZiF3(X:zi_base(zi_c)):zi_base(zi_c) = X
ZiF4(X:zi_base(int)):zi_base(int) = X
ZiF5(X:zi_base(float)):zi_base(float) = X
ZiF6(X:zi_base(any)):zi_base(any) = X
ZiF7(X:zi_base(int)):zi_base(int) = X
ZiF8(X:zi_base(zi_c)):zi_base(zi_c) = X

# An instance inside the argument, an option, an array and a tuple of it
ZiF9(X:zi_base(zi_base(zi_c))):zi_base(zi_base(zi_c)) = X
ZiF10(X:zi_base(zi_base(zi_d))):zi_base(zi_base(zi_d)) = X
ZiF11(X:zi_base(?zi_c)):zi_base(?zi_c) = X
ZiF12(X:zi_base(?zi_d)):zi_base(?zi_d) = X
ZiF13(X:zi_base([]zi_c)):zi_base([]zi_c) = X
ZiF14(X:zi_base([]zi_d)):zi_base([]zi_d) = X
ZiF15(X:zi_base(tuple(zi_c, int))):zi_base(tuple(zi_c, int)) = X
ZiF16(X:zi_base(tuple(zi_d, int))):zi_base(tuple(zi_d, int)) = X

# The super types of an instance: the super class has the instance's argument, and an option of it
ZiF17(X:zi_mid(zi_c)):zi_mid(zi_c) = X
ZiF18(X:zi_base(zi_c)):zi_base(zi_c) = X
ZiF19(X:zi_mid(zi_d)):zi_mid(zi_d) = X
ZiF20(X:zi_base(zi_c)):zi_base(zi_c) = X
ZiF21(X:zi_mid(zi_c)):zi_mid(zi_c) = X
ZiF22(X:zi_mid(zi_d)):zi_mid(zi_d) = X
ZiF23(X:zi_leaf(zi_c)):zi_leaf(zi_c) = X
ZiF24(X:zi_mid(?zi_c)):zi_mid(?zi_c) = X
ZiF25(X:zi_leaf(zi_d)):zi_leaf(zi_d) = X
ZiF26(X:zi_base(?zi_c)):zi_base(?zi_c) = X
ZiF27(X:zi_leaf(zi_c)):zi_leaf(zi_c) = X
ZiF28(X:zi_leaf(zi_d)):zi_leaf(zi_d) = X

# An interface an instance has, and two instances of the interface
ZiF29(X:zi_ifc(zi_c)):zi_ifc(zi_c) = X
ZiF30(X:zi_leaf(zi_c)):zi_leaf(zi_c) = X
ZiF31(X:zi_ifc(zi_d)):zi_ifc(zi_d) = X
ZiF32(X:zi_leaf(zi_d)):zi_leaf(zi_d) = X
ZiF33(X:zi_ifc(zi_c)):zi_ifc(zi_c) = X
ZiF34(X:zi_ifc(zi_d)):zi_ifc(zi_d) = X
ZiF35(X:zi_ifc(int)):zi_ifc(int) = X

# Two type parameters, one of them the super class's
ZiF36(X:zi_two(zi_c, zi_d)):zi_two(zi_c, zi_d) = X
ZiF37(X:zi_two(zi_d, zi_c)):zi_two(zi_d, zi_c) = X
ZiF38(X:zi_two(zi_d, zi_d)):zi_two(zi_d, zi_d) = X
ZiF39(X:zi_base(zi_d)):zi_base(zi_d) = X
ZiF40(X:zi_two(int, zi_c)):zi_two(int, zi_c) = X
ZiF41(X:zi_base(zi_c)):zi_base(zi_c) = X
ZiF42(X:zi_two(zi_c, zi_c)):zi_two(zi_c, zi_c) = X
ZiF43(X:zi_two(zi_d, zi_c)):zi_two(zi_d, zi_c) = X

# A method, a member of a function type and a `var` member: the argument on both sides of an arrow
ZiF44(X:zi_fn(zi_c)):zi_fn(zi_c) = X
ZiF45(X:zi_fn(zi_d)):zi_fn(zi_d) = X
ZiF46(X:zi_fn(zi_c)):zi_fn(zi_c) = X
ZiF47(X:zi_fn(int)):zi_fn(int) = X
ZiF48(X:zi_fn(float)):zi_fn(float) = X

# Structs
ZiF49(X:zi_st(zi_c)):zi_st(zi_c) = X
ZiF50(X:zi_st(zi_d)):zi_st(zi_d) = X
ZiF51(X:zi_st(int)):zi_st(int) = X
ZiF52(X:zi_st(float)):zi_st(float) = X
ZiF53(X:zi_one(int)):zi_one(int) = X
ZiF54(X:zi_one(float)):zi_one(float) = X
ZiF55(X:zi_one(zi_c)):zi_one(zi_c) = X
ZiF56(X:zi_one(zi_d)):zi_one(zi_d) = X
ZiF57(X:zi_one(zi_s)):zi_one(zi_s) = X
ZiF58(X:zi_s):zi_s = X
ZiF59(X:zi_st(zi_s)):zi_st(zi_s) = X

# Members whose types are instances with the argument
ZiF60(X:zi_deep(zi_c)):zi_deep(zi_c) = X
ZiF61(X:zi_deep(zi_d)):zi_deep(zi_d) = X
ZiF62(X:zi_deep(int)):zi_deep(int) = X
ZiF63(X:zi_deep(zi_c)):zi_deep(zi_c) = X

# Classes that inherit from an instance
ZiF64(X:zi_plain):zi_plain = X
ZiF65(X:zi_base(zi_c)):zi_base(zi_c) = X
ZiF66(X:zi_plain):zi_plain = X
ZiF67(X:zi_base(zi_d)):zi_base(zi_d) = X
ZiF68(X:zi_plain_mid):zi_plain_mid = X
ZiF69(X:zi_mid(zi_c)):zi_mid(zi_c) = X
ZiF70(X:zi_plain_mid):zi_plain_mid = X
ZiF71(X:zi_mid(zi_d)):zi_mid(zi_d) = X
ZiF72(X:zi_plain_mid):zi_plain_mid = X
ZiF73(X:zi_base(zi_c)):zi_base(zi_c) = X
ZiF74(X:zi_plain_mid):zi_plain_mid = X
ZiF75(X:zi_plain):zi_plain = X

# An alias of an instance: the join with another use of the instance has no alias
ZiF76(X:zi_alias):zi_alias = X
ZiF77(X:zi_base(zi_c)):zi_base(zi_c) = X
ZiF78(X:zi_alias):zi_alias = X
ZiF79(X:zi_base(zi_d)):zi_base(zi_d) = X
ZiF80(X:zi_alias):zi_alias = X
ZiF81(X:zi_alias):zi_alias = X
ZiF82(X:zi_mid(zi_c)):zi_mid(zi_c) = X
ZiF83(X:zi_alias):zi_alias = X

# An instance with a class, with `any` and with `comparable`
ZiF84(X:zi_c):zi_c = X
ZiF85(X:zi_base(zi_c)):zi_base(zi_c) = X
ZiF86(X:any):any = X
ZiF87(X:zi_base(zi_c)):zi_base(zi_c) = X
ZiF88(X:comparable):comparable = X
ZiF89(X:zi_st(int)):zi_st(int) = X
ZiF90(X:comparable):comparable = X
ZiF91(X:zi_st(zi_c)):zi_st(zi_c) = X

# Not handled until flow types: zi_c is concrete and zi_e is not, which the argument of an instance requires
ZiF92(X:zi_base(zi_c)):zi_base(zi_c) = X
ZiF93(X:zi_base(zi_e)):zi_base(zi_e) = X
ZiF94(X:zi_mid(zi_e)):zi_mid(zi_e) = X
ZiF95(X:zi_base(zi_c)):zi_base(zi_c) = X
ZiF96(X:zi_two(zi_e, zi_c)):zi_two(zi_e, zi_c) = X
ZiF97(X:zi_two(zi_c, zi_c)):zi_two(zi_c, zi_c) = X

# Data definitions, each of another instance
ZiD1:?zi_base(zi_c) = false
ZiD2:?zi_base(zi_d) = false
ZiD3:?zi_mid(zi_c) = false
ZiD4:?zi_leaf(zi_c) = false
ZiD5:?zi_two(zi_c, zi_d) = false
ZiD6:?zi_st(zi_c) = false
ZiD7:?zi_st(int) = false
ZiD8:?zi_one(int) = false
ZiD9:?zi_deep(zi_c) = false
ZiD10:?zi_fn(zi_c) = false
ZiD11:?zi_ifc(zi_c) = false
ZiD12:?zi_plain = false
ZiD13:?zi_alias = false

# The parameter of a class in a parameter alone, in a result alone and in both. The argument of a negative instance is required the other way around: the meet of two instances is the one that is a subtype of the other
zi_sink(t:type) := class{Put(X:t):void = {}}
zi_source(t:type) := class{Get():?t = false}
zi_both(t:type) := class{Map(X:t):?t = false}

# Aliases of types that have an instance in them: two uses of such a type are joined and met by their parts, with no alias, and one use, what one alias names, is itself
zi_opt_alias := ?zi_base(zi_c)
zi_opt_alias2 := ?zi_base(zi_c)
zi_array_alias := []zi_base(zi_c)
zi_tuple_alias := tuple(zi_base(zi_c), int)
zi_map_alias := [int]zi_base(zi_d)
zi_alias_alias := zi_alias
zi_opt_of_alias := ?zi_alias

# A parameter alone, a result alone, and both
ZiF98(X:zi_sink(zi_c)):zi_sink(zi_c) = X
ZiF99(X:zi_sink(zi_d)):zi_sink(zi_d) = X
ZiF100(X:zi_sink(zi_c)):zi_sink(zi_c) = X
ZiF101(X:zi_sink(int)):zi_sink(int) = X
ZiF102(X:zi_source(zi_c)):zi_source(zi_c) = X
ZiF103(X:zi_source(zi_d)):zi_source(zi_d) = X
ZiF104(X:zi_source(zi_c)):zi_source(zi_c) = X
ZiF105(X:zi_source(int)):zi_source(int) = X
ZiF106(X:zi_both(zi_c)):zi_both(zi_c) = X
ZiF107(X:zi_both(zi_d)):zi_both(zi_d) = X
ZiF108(X:zi_both(zi_c)):zi_both(zi_c) = X
ZiF109(X:zi_both(int)):zi_both(int) = X
ZiF110(X:zi_sink(int)):zi_sink(int) = X

# The same with zi_e, which is not concrete
ZiF111(X:zi_sink(zi_c)):zi_sink(zi_c) = X
ZiF112(X:zi_sink(zi_e)):zi_sink(zi_e) = X
ZiF113(X:zi_sink(zi_c)):zi_sink(zi_c) = X
ZiF114(X:zi_source(zi_c)):zi_source(zi_c) = X
ZiF115(X:zi_source(zi_e)):zi_source(zi_e) = X
ZiF116(X:zi_source(zi_c)):zi_source(zi_c) = X
ZiF117(X:zi_both(zi_c)):zi_both(zi_c) = X
ZiF118(X:zi_both(zi_e)):zi_both(zi_e) = X
ZiF119(X:zi_both(zi_c)):zi_both(zi_c) = X

# Aliases of an option, an array, a tuple and a map of an instance, an alias of an alias, and an option of an alias
ZiF120(X:zi_opt_alias):zi_opt_alias = X
ZiF121(X:?zi_base(zi_c)):?zi_base(zi_c) = X
ZiF122(X:zi_opt_alias2):zi_opt_alias2 = X
ZiF123(X:zi_opt_alias):zi_opt_alias = X
ZiF124(X:zi_opt_alias):zi_opt_alias = X
ZiF125(X:zi_array_alias):zi_array_alias = X
ZiF126(X:[]zi_base(zi_c)):[]zi_base(zi_c) = X
ZiF127(X:zi_array_alias):zi_array_alias = X
ZiF128(X:zi_tuple_alias):zi_tuple_alias = X
ZiF129(X:tuple(zi_base(zi_c), int)):tuple(zi_base(zi_c), int) = X
ZiF130(X:zi_tuple_alias):zi_tuple_alias = X
ZiF131(X:zi_map_alias):zi_map_alias = X
ZiF132(X:[int]zi_base(zi_d)):[int]zi_base(zi_d) = X
ZiF133(X:zi_alias_alias):zi_alias_alias = X
ZiF134(X:zi_alias):zi_alias = X
ZiF135(X:zi_alias_alias):zi_alias_alias = X
ZiF136(X:zi_base(zi_c)):zi_base(zi_c) = X
ZiF137(X:zi_alias_alias):zi_alias_alias = X
ZiF138(X:zi_opt_of_alias):zi_opt_of_alias = X
ZiF139(X:?zi_alias):?zi_alias = X
ZiF140(X:zi_opt_of_alias):zi_opt_of_alias = X
ZiF141(X:zi_opt_alias):zi_opt_alias = X
ZiF142(X:?zi_base(zi_d)):?zi_base(zi_d) = X
