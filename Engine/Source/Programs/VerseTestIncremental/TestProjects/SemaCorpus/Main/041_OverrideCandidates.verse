# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Members that override where the test of the two types asks whether a class is concrete: the types are instances of `zi_base` of `036_Instances.verse` with classes as arguments, and a class that is the argument may be concrete only through an override, of the member that is linked or of another. Whether a class is concrete reads which data member with a value overrides which, with no type, so the link of a member may ask it. Every fact `semacompare Main` lists of this file is expected to be `same`. No two data definitions here have one instance in their type, as in `036_Instances.verse`, and no definition of the module is typed by an instance of a class that is concrete only through an override: the legacy compiler's type of such an instance keeps what the class was when the type was written.

zoc_c := class{V:int = 0}
zoc_d := class(zoc_c){W:int = 0}

# A method whose result is an instance with its own class, over one with the class it inherits from. The class is concrete only through the override of `N`.
zoc_fn_p := class{N:int, G():?zi_base(zoc_fn_p) = false}
zoc_fn_q := class(zoc_fn_p){N<override>:int = 1, G<override>():?zi_base(zoc_fn_q) = false}

# Data whose types are instances with two classes that are not the classes of the members
zoc_un_p := class{M:?zi_base(zoc_c) = false}
zoc_un_q := class(zoc_un_p){M<override>:?zi_base(zoc_d) = false}

# The argument is the member's own class, which is not concrete, as the class it inherits from
zoc_lazy_p := class{M:?zi_base(zoc_lazy_p) = false, N:int}
zoc_lazy_q := class(zoc_lazy_p){M<override>:?zi_base(zoc_lazy_q) = false}

# The argument is the member's own class, which is concrete only through an override of another member, in a chain of three
zoc_chain_p := class{M:?zi_base(zoc_chain_p) = false, N:int}
zoc_chain_q := class(zoc_chain_p){M<override>:?zi_base(zoc_chain_q) = false, N<override>:int = 1}
zoc_chain_r := class(zoc_chain_q){M<override>:?zi_base(zoc_chain_r) = false}

# The two classes that are arguments are concrete only through the member that is linked
zoc_self_p := class{M:?zi_base(zoc_self_q)}
zoc_self_q := class(zoc_self_p){M<override>:?zi_base(zoc_self_x) = false}
zoc_self_x := class(zoc_self_q){}

# A class that is concrete only through an override, and a class below it, as the arguments
zoc_by_c0 := class{V:int}
zoc_by_c2 := class(zoc_by_c0){V<override>:int = 0}
zoc_by_d2 := class(zoc_by_c2){}
zoc_by_p := class{M:?zi_base(zoc_by_c2) = false}
zoc_by_q := class(zoc_by_p){M<override>:?zi_base(zoc_by_d2) = false}

# Two pairs of classes, the data of each typed by an instance of a class of the other pair
zoc_ea_p := class{M:?zi_base(zoc_eb_p) = false, K:int}
zoc_ea_q := class(zoc_ea_p){M<override>:?zi_base(zoc_eb_q) = false, K<override>:int = 1}
zoc_eb_p := class{M:?zi_base(zoc_ea_p) = false, K:int}
zoc_eb_q := class(zoc_eb_p){M<override>:?zi_base(zoc_ea_q) = false, K<override>:int = 2}

# A class that is concrete only through an override is the argument in an override of another class, whose class is the argument in an override of the first
zoc_arg_p := class{K:int, H:?zi_base(zoc_arg_h) = false}
zoc_arg_q := class(zoc_arg_p){K<override>:int = 1, H<override>:?zi_base(zoc_arg_i) = false}
zoc_arg_h := class{L:int, M:?zi_base(zoc_arg_p) = false}
zoc_arg_i := class(zoc_arg_h){L<override>:int = 2, M<override>:?zi_base(zoc_arg_q) = false}

# Through an interface: its data gets a value in a class and is overridden again below, and a second interface adds data typed by a class of the chain
zoc_if_i := interface{K:int, M:?zi_base(zoc_if_i) = false}
zoc_if_p := class(zoc_if_i){K<override>:int = 1, M<override>:?zi_base(zoc_if_p) = false}
zoc_if_q := class(zoc_if_p){M<override>:?zi_base(zoc_if_q) = false}
zoc_if_j := interface(zoc_if_i){N:??zi_base(zoc_if_q) = false}
zoc_if_r := class(zoc_if_q, zoc_if_j){N<override>:??zi_base(zoc_if_r) = false, K<override>:int = 3}

# A method with `override` and one inherited function, whose parameter is an instance with the other class: whether each class is concrete reads the data that overrides, and no type of the method
zoc_m_p := class{K:int = 0, F(X:zi_base(zoc_m_q)):void = {}}
zoc_m_q := class(zoc_m_p){K<override>:int = 1, F<override>(X:zi_base(zoc_m_p)):void = {}}

# A method that overrides one of two inherited functions, in a class with data that overrides: the types choose the function, and not the data
zoc_o_p := class{K:int, F(X:int):void = {}, F(X:zoc_c):void = {}}
zoc_o_q := class(zoc_o_p){K<override>:int = 1, F<override>(X:zoc_c):void = {}}
zoc_o_r := class(zoc_o_q){F<override>(X:int):void = {}, F<override>(X:zoc_c):void = {}}

# The parameter of a method that overrides is named through an alias: an edit of the alias changes the types of the two methods and not what the classes are
zoc_al := zoc_c
zoc_al_p := class{K:int, F(X:zoc_al):void = {}}
zoc_al_q := class(zoc_al_p){K<override>:int = 1, F<override>(X:zoc_al):void = {}}
