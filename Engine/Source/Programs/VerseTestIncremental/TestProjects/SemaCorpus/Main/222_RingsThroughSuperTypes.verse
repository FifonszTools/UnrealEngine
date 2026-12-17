# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Classes and interfaces whose super type is an instance of a parametric type over the class itself, and a base whose member holds its derived class where one of the two is the class of a parametric type, each also with the definitions in another order. Each program is in a module of its own. Every definition here is valid.

# Super is an instance over the class
rst_s1 := module:
    p(t:type) := class{}
    c := class(p(c)){}

# Super is an instance over the class, class first
rst_s1o := module:
    c := class(p(c)){}
    p(t:type) := class{}

# The instance has a member of the argument
rst_s2 := module:
    p(t:type) := class{X:?t = false}
    c := class(p(c)){}

# The instance has a member of the argument, class first
rst_s2o := module:
    c := class(p(c)){}
    p(t:type) := class{X:?t = false}

# Interface over the class with an override
rst_s3 := module:
    i(t:type) := interface{F():?t}
    c := class(i(c)){F<override>():?c = false}

# Interface over the class with an override, class first
rst_s3o := module:
    c := class(i(c)){F<override>():?c = false}
    i(t:type) := interface{F():?t}

# Interface ring through a parametric interface
rst_s4 := module:
    i(t:type) := interface{}
    j := interface(i(j)){}

# Interface ring through a parametric interface, other order
rst_s4o := module:
    j := interface(i(j)){}
    i(t:type) := interface{}

# Two classes through instances of each other
rst_s5 := module:
    p(t:type) := class{}
    a := class(p(b)){}
    b := class(p(a)){}

# Two classes through instances of each other, other order
rst_s5o := module:
    b := class(p(a)){}
    a := class(p(b)){}
    p(t:type) := class{}

# Class under instance that inherits from an instance over the class
rst_s14 := module:
    p(t:type) := class{}
    q(t:type) := class(p(t)){}
    c := class(q(c)){}

# The base is plain, the derived parametric and held by the base
rst_q4 := module:
    node := class{Next:?leaf(int) = false}
    leaf(t:type) := class(node){}

# Derived first
rst_q4o := module:
    leaf(t:type) := class(node){}
    node := class{Next:?leaf(int) = false}

# The base is parametric, the derived plain and held by the base
rst_q5 := module:
    node(t:type) := class{Next:?leaf = false}
    leaf := class(node(int)){}

# Derived first
rst_q5o := module:
    leaf := class(node(int)){}
    node(t:type) := class{Next:?leaf = false}
