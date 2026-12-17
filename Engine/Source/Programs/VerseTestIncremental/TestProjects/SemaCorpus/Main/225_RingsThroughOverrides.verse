# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Members that override where the type of the override is the overriding class, known through the class's own instance of a parametric type, a sibling class or an alias, each also with the definitions in another order. Each program is in a module of its own. Every definition here is valid.

# Override whose type is the overriding class
rov_o1 := module:
    b := class{X:?b = false}
    d := class(b){X<override>:?d = false}

# Other order
rov_o1o := module:
    d := class(b){X<override>:?d = false}
    b := class{X:?b = false}

# Override through the class's own instance super
rov_o2 := module:
    p(t:type) := class{X:?t = false}
    d := class(p(d)){X<override>:?d = false}

# Other order
rov_o2o := module:
    d := class(p(d)){X<override>:?d = false}
    p(t:type) := class{X:?t = false}

# Override narrowed to a subclass of the instance argument
rov_o3 := module:
    p(t:type) := class{X:?t = false}
    d := class(p(d)){X<override>:?e = false}
    e := class(d){}

# Other order
rov_o3o := module:
    e := class(d){}
    d := class(p(d)){X<override>:?e = false}
    p(t:type) := class{X:?t = false}

# Override of a method known through the class's own instance
rov_o4 := module:
    i(t:type) := interface{Get():?t}
    d := class(i(d)){Get<override>():?d = false}
    F(X:d):?d = X.Get()

# Other order
rov_o4o := module:
    F(X:d):?d = X.Get()
    d := class(i(d)){Get<override>():?d = false}
    i(t:type) := interface{Get():?t}

# Override typed by an alias of the option of the overriding class
rov_o5 := module:
    b := class{X:?b = false}
    d := class(b){X<override>:al = false}
    al := ?d

# Other order
rov_o5o := module:
    al := ?d
    d := class(b){X<override>:al = false}
    b := class{X:?b = false}

# A member whose type is the type function of the overriding class in a sibling override
rov_o6 := module:
    b := class{X:any = 0; Y:any = 0}
    d := class(b){X<override>:?d = false; Y<override>:[]d = array{}}

# A member read through a class whose override wins over the inherited
rov_o9 := module:
    b := class{X:any = 0}
    d := class(b){X<override>:int = 1}
    F(V:d):int = V.X

# Other order
rov_o9o := module:
    F(V:d):int = V.X
    d := class(b){X<override>:int = 1}
    b := class{X:any = 0}

# Override in a subclass whose type is a sibling subclass of the same base
rov_o10 := module:
    b := class{X:?b = false}
    d1 := class(b){X<override>:?d2 = false}
    d2 := class(b){X<override>:?d1 = false}

# Other order
rov_o10o := module:
    d2 := class(b){X<override>:?d1 = false}
    d1 := class(b){X<override>:?d2 = false}
    b := class{X:?b = false}

# Override method whose parameter is the base and result the derived, each named in the other's member
rov_o11 := module:
    b := class{Make(X:d):?b = false}
    d := class(b){Make<override>(X:b):?d = false}

# Other order
rov_o11o := module:
    d := class(b){Make<override>(X:b):?d = false}
    b := class{Make(X:d):?b = false}

# Override of an instance member in a parametric subclass over itself
rov_o12 := module:
    p(t:type) := class{X:?t = false}
    q(t:type) := class(p(q(t))){X<override>:?q(t) = false}

# With a use
rov_o12u := module:
    p(t:type) := class{X:?t = false}
    q(t:type) := class(p(q(t))){X<override>:?q(t) = false}
    D:?q(int) = false

# The type of an inherited member depends on which base's override is nearer
rov_o14 := module:
    b := class{X:any = 0}
    m := class(b){X<override>:comparable = 0}
    d := class(m){X<override>:int = 0}
    e := class(d){}
    F(V:e):int = V.X
