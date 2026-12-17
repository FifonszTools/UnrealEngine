# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Unions in rings through type functions, aliases and modules: a payload that is an alias of a type function called with the union, a payload that is a subtype of a union that holds this one, an interface whose method returns the union that holds it, aliases of instances of a parametric union that holds itself, an array of instances of a parametric class of the union, a variant named as a module, and a ring inside a used module, each program in two orders of its definitions

# payload alias of type function call, as written
utf1a_o5u := union{Utf1aX:int, Utf1aY:utf1a_o5al}

utf1a_o5al := utf1a_o5tf(utf1a_o5u)

utf1a_o5tf(utf1a_t:type) := ?utf1a_t

# payload alias of type function call, in the other order
utf1b_o5tf(utf1b_t:type) := ?utf1b_t

utf1b_o5al := utf1b_o5tf(utf1b_o5u)

utf1b_o5u := union{Utf1bX:int, Utf1bY:utf1b_o5al}

# payload subtype of other union, as written
utf2a_o8b := union{Utf2aT:subtype(utf2a_o8a), Utf2aW:int}

utf2a_o8a := union{Utf2aX:int, Utf2aY:?utf2a_o8b}

# payload subtype of other union, in the other order
utf2b_o8a := union{Utf2bX:int, Utf2bY:?utf2b_o8b}

utf2b_o8b := union{Utf2bT:subtype(utf2b_o8a), Utf2bW:int}

# union interface ring, as written
utf3a_o12i := interface{Utf3aF():utf3a_o12u}

utf3a_o12u := union{Utf3aX:int, Utf3aY:utf3a_o12i}

utf3a_o12c := class(utf3a_o12i){Utf3aF<override>():utf3a_o12u = utf3a_o12u.Utf3aX(0)}

# union interface ring, in the other order
utf3b_o12c := class(utf3b_o12i){Utf3bF<override>():utf3b_o12u = utf3b_o12u.Utf3bX(0)}

utf3b_o12u := union{Utf3bX:int, Utf3bY:utf3b_o12i}

utf3b_o12i := interface{Utf3bF():utf3b_o12u}

# aliases of parametric union instances, as written
utf4a_o16p(utf4a_t:type) := union{Utf4aA:utf4a_t, Utf4aB:?utf4a_o16p(utf4a_t)}

utf4a_o16al := utf4a_o16p(utf4a_o16bl)

utf4a_o16bl := utf4a_o16p(int)

Utf4aO16D:?utf4a_o16al = false

# aliases of parametric union instances, in the other order
Utf4bO16D:?utf4b_o16al = false

utf4b_o16bl := utf4b_o16p(int)

utf4b_o16al := utf4b_o16p(utf4b_o16bl)

utf4b_o16p(utf4b_t:type) := union{Utf4bA:utf4b_t, Utf4bB:?utf4b_o16p(utf4b_t)}

# union payload array of own instance class, as written
utf5a_o17u := union{Utf5aX:int, Utf5aY:[]utf5a_o17p(utf5a_o17u)}

utf5a_o17p(utf5a_t:type) := class{Utf5aV:[]utf5a_t = array{}}

Utf5aO17D:utf5a_o17u = utf5a_o17u.Utf5aY(array{})

# union payload array of own instance class, in the other order
Utf5bO17D:utf5b_o17u = utf5b_o17u.Utf5bY(array{})

utf5b_o17p(utf5b_t:type) := class{Utf5bV:[]utf5b_t = array{}}

utf5b_o17u := union{Utf5bX:int, Utf5bY:[]utf5b_o17p(utf5b_o17u)}

# union variant named as module, as written
Utf6aO18M := module{}

utf6a_o18u := union{Utf6aO18M:int, Utf6aY:float}

Utf6aO18D:utf6a_o18u = utf6a_o18u.Utf6aY(1.0)

# union variant named as module, in the other order
Utf6bO18D:utf6b_o18u = utf6b_o18u.Utf6bY(1.0)

utf6b_o18u := union{Utf6bO18M:int, Utf6bY:float}

Utf6bO18M := module{}

# union named as own variant payload module data, as written
Utf7aO19M := module:
    utf7a_o19u<public> := union{Utf7aX:int, Utf7aY:?(utf7a_o19c)}
    utf7a_o19c<public> := class<computes>{Utf7aU:?utf7a_o19u = false}

using{Utf7aO19M}

Utf7aO19D:?utf7a_o19u = false

# union named as own variant payload module data, in the other order
Utf7bO19D:?utf7b_o19u = false

using{Utf7bO19M}

Utf7bO19M := module:
    utf7b_o19u<public> := union{Utf7bX:int, Utf7bY:?(utf7b_o19c)}
    utf7b_o19c<public> := class<computes>{Utf7bU:?utf7b_o19u = false}
