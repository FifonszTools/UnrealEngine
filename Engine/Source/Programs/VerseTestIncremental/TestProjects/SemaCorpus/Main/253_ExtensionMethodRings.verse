# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Extension methods written before the types they extend and the types of their results

# Extension over a class written after, result a class written after
rex_e1 := module:
    rex_U():rex_d = rex_c{}.rex_F()
    (rex_X:rex_c).rex_F():rex_d = rex_d{}
    rex_c := class{}
    rex_d := class{}

# Other order
rex_e1o := module:
    rex_d := class{}
    rex_c := class{}
    (rex_X:rex_c).rex_F():rex_d = rex_d{}
    rex_U():rex_d = rex_c{}.rex_F()

# Extensions of one name over two classes
rex_e5 := module:
    rex_U():int = rex_a{}.rex_F()
    rex_V():float = rex_b{}.rex_F()
    (rex_X:rex_a).rex_F():int = 1
    (rex_X:rex_b).rex_F():float = 2.0
    rex_a := class{}
    rex_b := class{}

# Other order
rex_e5o := module:
    rex_b := class{}
    rex_a := class{}
    (rex_X:rex_b).rex_F():float = 2.0
    (rex_X:rex_a).rex_F():int = 1
    rex_V():float = rex_b{}.rex_F()
    rex_U():int = rex_a{}.rex_F()

# Extensions with a return type that call each other
rex_e7 := module:
    rex_U():int = rex_c{}.rex_F()
    (rex_X:rex_c).rex_F():int = rex_X.rex_G()
    (rex_X:rex_c).rex_G():int = rex_X.rex_F()
    rex_c := class{rex_A:int = 0}

# Other order
rex_e7o := module:
    rex_c := class{rex_A:int = 0}
    (rex_X:rex_c).rex_G():int = rex_X.rex_F()
    (rex_X:rex_c).rex_F():int = rex_X.rex_G()
    rex_U():int = rex_c{}.rex_F()

# An extension over the instance a class inherits over itself
rex_e8 := module:
    rex_U():rex_c = rex_c{}.rex_F()
    (rex_X:rex_p(rex_c)).rex_F():rex_c = rex_c{}
    rex_c := class(rex_p(rex_c)){}
    rex_p(t:type) := class{}

# Other order
rex_e8o := module:
    rex_p(t:type) := class{}
    rex_c := class(rex_p(rex_c)){}
    (rex_X:rex_p(rex_c)).rex_F():rex_c = rex_c{}
    rex_U():rex_c = rex_c{}.rex_F()

# An extension over a type variable bounded by a class written after
rex_e9 := module:
    rex_U():rex_d = rex_d{}.rex_F()
    (rex_X:t where t:subtype(rex_c)).rex_F():t = rex_X
    rex_d := class(rex_c){}
    rex_c := class{}

# Other order
rex_e9o := module:
    rex_c := class{}
    rex_d := class(rex_c){}
    (rex_X:t where t:subtype(rex_c)).rex_F():t = rex_X
    rex_U():rex_d = rex_d{}.rex_F()

# An extension over an alias written after
rex_e10 := module:
    rex_U():int = rex_c{}.rex_F()
    (rex_X:rex_al).rex_F():int = 1
    rex_al := rex_c
    rex_c := class{}

# Other order
rex_e10o := module:
    rex_c := class{}
    rex_al := rex_c
    (rex_X:rex_al).rex_F():int = 1
    rex_U():int = rex_c{}.rex_F()

# Extensions over an array and an option of a class
rex_e11 := module:
    rex_U():int = array{rex_c{}}.rex_F()
    rex_V():int = option{rex_c{}}.rex_G()
    (rex_X:[]rex_c).rex_F():int = 1
    (rex_X:?rex_c).rex_G():int = 2
    rex_c := class{}

# Other order
rex_e11o := module:
    rex_c := class{}
    (rex_X:?rex_c).rex_G():int = 2
    (rex_X:[]rex_c).rex_F():int = 1
    rex_V():int = option{rex_c{}}.rex_G()
    rex_U():int = array{rex_c{}}.rex_F()

# A method whose result is typed by a type function, called through an extension over the class
rex_e14 := module:
    rex_c := class{rex_M():rex_mk(rex_c) = false}
    (rex_X:rex_c).rex_F():rex_mk(rex_c) = rex_X.rex_M()
    rex_mk(t:type) := ?t

# Other order
rex_e14o := module:
    rex_mk(t:type) := ?t
    (rex_X:rex_c).rex_F():rex_mk(rex_c) = rex_X.rex_M()
    rex_c := class{rex_M():rex_mk(rex_c) = false}

# Extensions of one name over a struct and over a class
rex_e16 := module:
    rex_U():int = rex_s{}.rex_F()
    (rex_X:rex_s).rex_F():int = 1
    (rex_X:rex_c).rex_F():int = 2
    rex_s := struct{}
    rex_c := class{}

# Other order
rex_e16o := module:
    rex_c := class{}
    rex_s := struct{}
    (rex_X:rex_c).rex_F():int = 2
    (rex_X:rex_s).rex_F():int = 1
    rex_U():int = rex_s{}.rex_F()

# Extensions of one name over two classes with one base, called on the base method result
rex_e17 := module:
    rex_U():int = rex_a{}.rex_G().rex_F()
    (rex_X:rex_a).rex_F():int = 1
    (rex_X:rex_b).rex_F():int = 2
    rex_a := class(rex_c){rex_G():rex_b = rex_b{}}
    rex_b := class(rex_c){}
    rex_c := class{}

# Other order
rex_e17o := module:
    rex_c := class{}
    rex_b := class(rex_c){}
    rex_a := class(rex_c){rex_G():rex_b = rex_b{}}
    (rex_X:rex_b).rex_F():int = 2
    (rex_X:rex_a).rex_F():int = 1
    rex_U():int = rex_a{}.rex_G().rex_F()

# An extension over a class and a method of its subclass of one name and other parameters
rex_e18 := module:
    rex_U():int = rex_d{}.rex_F(1)
    rex_V():int = rex_d{}.rex_F(1.0)
    (rex_X:rex_c).rex_F(rex_Y:int):int = rex_Y
    rex_d := class(rex_c){rex_F(rex_Y:float):int = 1}
    rex_c := class{}

# Other order
rex_e18o := module:
    rex_c := class{}
    rex_d := class(rex_c){rex_F(rex_Y:float):int = 1}
    (rex_X:rex_c).rex_F(rex_Y:int):int = rex_Y
    rex_V():int = rex_d{}.rex_F(1.0)
    rex_U():int = rex_d{}.rex_F(1)

# An extension over a parametric class over the class, written before both
rex_e19 := module:
    (rex_X:rex_p(t) where t:type).rex_F():?t = rex_X.rex_V
    rex_c := class{rex_M():?rex_c = rex_p(rex_c){}.rex_F()}
    rex_p(t:type) := class{rex_V:?t = false}

# Other order
rex_e19o := module:
    rex_p(t:type) := class{rex_V:?t = false}
    rex_c := class{rex_M():?rex_c = rex_p(rex_c){}.rex_F()}
    (rex_X:rex_p(t) where t:type).rex_F():?t = rex_X.rex_V

# An extension over tuple of two classes that hold each other
rex_e20 := module:
    (rex_X:tuple(rex_a, rex_b)).rex_F():rex_a = rex_X(0)
    rex_U():rex_a = (rex_a{}, rex_b{}).rex_F()
    rex_a := class{rex_B:?rex_b = false}
    rex_b := class{rex_A:?rex_a = false}

# Other order
rex_e20o := module:
    rex_b := class{rex_A:?rex_a = false}
    rex_a := class{rex_B:?rex_b = false}
    rex_U():rex_a = (rex_a{}, rex_b{}).rex_F()
    (rex_X:tuple(rex_a, rex_b)).rex_F():rex_a = rex_X(0)
