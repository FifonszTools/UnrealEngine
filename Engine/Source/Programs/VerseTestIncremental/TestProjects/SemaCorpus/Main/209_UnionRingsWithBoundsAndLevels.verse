# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Unions in rings with bounds, bodies and scoped levels: variants of one name in two unions, a class of the ring as a bound, a use in a body written first, a variant as a function value, payloads that are arrays, maps and enumerations, an interface, a union as a map key, in a function type, in an override, in a persistable class and in a parameter default written before the union, and a level on a union that its module uses, each program in two orders of its definitions; a level is written before the definition that names it

# variants same name two unions, as written
ubr1a_i6a := union{Ubr1aV:int, Ubr1aW:?ubr1a_i6b}

ubr1a_i6b := union{Ubr1aV:float, Ubr1aW:?ubr1a_i6a}

Ubr1aI6F(Ubr1aA:ubr1a_i6a):int = case(Ubr1aA) { ubr1a_i6a.Ubr1aV(Ubr1aN:int) => Ubr1aN; _ => 0 }

# variants same name two unions, in the other order
Ubr1bI6F(Ubr1bA:ubr1b_i6a):int = case(Ubr1bA) { ubr1b_i6a.Ubr1bV(Ubr1bN:int) => Ubr1bN; _ => 0 }

ubr1b_i6b := union{Ubr1bV:float, Ubr1bW:?ubr1b_i6a}

ubr1b_i6a := union{Ubr1bV:int, Ubr1bW:?ubr1b_i6b}

# bound is class of ring, as written
ubr2a_i8c := class<computes>{Ubr2aU:?ubr2a_i8u = false}

ubr2a_i8u := union{Ubr2aX:int, Ubr2aY:ubr2a_i8p(ubr2a_i8c)}

ubr2a_i8p(ubr2a_t:subtype(ubr2a_i8c)) := union{Ubr2aA:ubr2a_t, Ubr2aB:void}

# bound is class of ring, in the other order
ubr2b_i8p(ubr2b_t:subtype(ubr2b_i8c)) := union{Ubr2bA:ubr2b_t, Ubr2bB:void}

ubr2b_i8u := union{Ubr2bX:int, Ubr2bY:ubr2b_i8p(ubr2b_i8c)}

ubr2b_i8c := class<computes>{Ubr2bU:?ubr2b_i8u = false}

# parametric union type then body, as written
ubr3a_i10p(ubr3a_t:type) := union{Ubr3aA:ubr3a_t, Ubr3aB:?ubr3a_i10p(ubr3a_t)}

Ubr3aI10D:?ubr3a_i10p(int) = false

Ubr3aI10F():ubr3a_i10p(int) = ubr3a_i10p(int).Ubr3aA(1)

# parametric union type then body, in the other order
Ubr3bI10F():ubr3b_i10p(int) = ubr3b_i10p(int).Ubr3bA(1)

Ubr3bI10D:?ubr3b_i10p(int) = false

ubr3b_i10p(ubr3b_t:type) := union{Ubr3bA:ubr3b_t, Ubr3bB:?ubr3b_i10p(ubr3b_t)}

# union ring body first, as written
Ubr4aI11F():ubr4a_i11a = ubr4a_i11a.Ubr4aX(1)

ubr4a_i11a := union{Ubr4aX:int, Ubr4aY:?ubr4a_i11b}

ubr4a_i11b := union{Ubr4aZ:float, Ubr4aW:ubr4a_i11a}

Ubr4aI11G(Ubr4aB:ubr4a_i11b):int = case(Ubr4aB) { ubr4a_i11b.Ubr4aW(Ubr4aA:ubr4a_i11a) => 1; _ => 0 }

# union ring body first, in the other order
Ubr4bI11G(Ubr4bB:ubr4b_i11b):int = case(Ubr4bB) { ubr4b_i11b.Ubr4bW(Ubr4bA:ubr4b_i11a) => 1; _ => 0 }

ubr4b_i11b := union{Ubr4bZ:float, Ubr4bW:ubr4b_i11a}

ubr4b_i11a := union{Ubr4bX:int, Ubr4bY:?ubr4b_i11b}

Ubr4bI11F():ubr4b_i11a = ubr4b_i11a.Ubr4bX(1)

# variant as function value, as written
ubr5a_i12a := union{Ubr5aX:int, Ubr5aY:?ubr5a_i12b}

ubr5a_i12b := union{Ubr5aZ:float, Ubr5aW:?ubr5a_i12a}

Ubr5aI12F:type{_(:int)<converges><closed>:ubr5a_i12a} = ubr5a_i12a.Ubr5aX

Ubr5aI12G():ubr5a_i12a = Ubr5aI12F(3)

# variant as function value, in the other order
Ubr5bI12G():ubr5b_i12a = Ubr5bI12F(3)

Ubr5bI12F:type{_(:int)<converges><closed>:ubr5b_i12a} = ubr5b_i12a.Ubr5bX

ubr5b_i12b := union{Ubr5bZ:float, Ubr5bW:?ubr5b_i12a}

ubr5b_i12a := union{Ubr5bX:int, Ubr5bY:?ubr5b_i12b}

# payload type of class with union default, as written
ubr6a_i13u := union{Ubr6aX:int, Ubr6aY:[]ubr6a_i13c}

ubr6a_i13c := class<computes>{Ubr6aU:ubr6a_i13u = ubr6a_i13u.Ubr6aY(array{})}

Ubr6aI13Use:ubr6a_i13c = ubr6a_i13c{}

# payload type of class with union default, in the other order
Ubr6bI13Use:ubr6b_i13c = ubr6b_i13c{}

ubr6b_i13c := class<computes>{Ubr6bU:ubr6b_i13u = ubr6b_i13u.Ubr6bY(array{})}

ubr6b_i13u := union{Ubr6bX:int, Ubr6bY:[]ubr6b_i13c}

# union map value ring, as written
ubr7a_i15a := union{Ubr7aX:[int]ubr7a_i15b, Ubr7aY:int}

ubr7a_i15b := union{Ubr7aZ:[string]ubr7a_i15a, Ubr7aW:float}

Ubr7aI15Use:ubr7a_i15a = ubr7a_i15a.Ubr7aY(1)

# union map value ring, in the other order
Ubr7bI15Use:ubr7b_i15a = ubr7b_i15a.Ubr7bY(1)

ubr7b_i15b := union{Ubr7bZ:[string]ubr7b_i15a, Ubr7bW:float}

ubr7b_i15a := union{Ubr7bX:[int]ubr7b_i15b, Ubr7bY:int}

# interface method union ring, as written
ubr8a_i16i := interface{Ubr8aF(Ubr8aU:ubr8a_i16u):?ubr8a_i16u}

ubr8a_i16u := union{Ubr8aX:int, Ubr8aY:?ubr8a_i16c}

ubr8a_i16c := class(ubr8a_i16i){Ubr8aF<override>(Ubr8aU:ubr8a_i16u):?ubr8a_i16u = false}

# interface method union ring, in the other order
ubr8b_i16c := class(ubr8b_i16i){Ubr8bF<override>(Ubr8bU:ubr8b_i16u):?ubr8b_i16u = false}

ubr8b_i16u := union{Ubr8bX:int, Ubr8bY:?ubr8b_i16c}

ubr8b_i16i := interface{Ubr8bF(Ubr8bU:ubr8b_i16u):?ubr8b_i16u}

# union enum payload ring, as written
ubr9a_i17e := enum{Ubr9aA, Ubr9aB}

ubr9a_i17u := union{Ubr9aX:ubr9a_i17e, Ubr9aY:?ubr9a_i17v}

ubr9a_i17v := union{Ubr9aZ:[ubr9a_i17e]ubr9a_i17u, Ubr9aW:int}

# union enum payload ring, in the other order
ubr9b_i17v := union{Ubr9bZ:[ubr9b_i17e]ubr9b_i17u, Ubr9bW:int}

ubr9b_i17u := union{Ubr9bX:ubr9b_i17e, Ubr9bY:?ubr9b_i17v}

ubr9b_i17e := enum{Ubr9bA, Ubr9bB}

# union map key before, as written
Ubr10aL1D:[ubr10a_l1u]int = map{}

ubr10a_l1u := union{Ubr10aX:int, Ubr10aY:float}

Ubr10aL1E:int = 0

# union map key before, in the other order
Ubr10bL1E:int = 0

ubr10b_l1u := union{Ubr10bX:int, Ubr10bY:float}

Ubr10bL1D:[ubr10b_l1u]int = map{}

# union function type data, as written
Ubr11aL5D:type{_(:ubr11a_l5u)<computes>:int} = Ubr11aL5F

Ubr11aL5F(Ubr11aU:ubr11a_l5u)<computes>:int = 0

ubr11a_l5u := union{Ubr11aX:int, Ubr11aY:float}

# union function type data, in the other order
ubr11b_l5u := union{Ubr11bX:int, Ubr11bY:float}

Ubr11bL5F(Ubr11bU:ubr11b_l5u)<computes>:int = 0

Ubr11bL5D:type{_(:ubr11b_l5u)<computes>:int} = Ubr11bL5F

# union override type before, as written
ubr12a_l6b := class{Ubr12aF():?ubr12a_l6u = false}

ubr12a_l6d := class(ubr12a_l6b){Ubr12aF<override>():?ubr12a_l6u = false}

ubr12a_l6u := union{Ubr12aX:int, Ubr12aY:float}

# union override type before, in the other order
ubr12b_l6u := union{Ubr12bX:int, Ubr12bY:float}

ubr12b_l6d := class(ubr12b_l6b){Ubr12bF<override>():?ubr12b_l6u = false}

ubr12b_l6b := class{Ubr12bF():?ubr12b_l6u = false}

# union persistable member before, as written
ubr13a_l7c := class<final><persistable>{Ubr13aU:ubr13a_l7u = ubr13a_l7u.Ubr13aX(0)}

ubr13a_l7u := union<persistable>{Ubr13aX:int, Ubr13aY:float}

Ubr13aL7E:int = 0

# union persistable member before, in the other order
Ubr13bL7E:int = 0

ubr13b_l7u := union<persistable>{Ubr13bX:int, Ubr13bY:float}

ubr13b_l7c := class<final><persistable>{Ubr13bU:ubr13b_l7u = ubr13b_l7u.Ubr13bX(0)}

# union parameter default before, as written
Ubr14aL11F(?Ubr14aU:ubr14a_l11u = ubr14a_l11u.Ubr14aX(0)):int = 0

ubr14a_l11u := union{Ubr14aX:int, Ubr14aY:float}

Ubr14aL11G():int = Ubr14aL11F()

# union parameter default before, in the other order
Ubr14bL11G():int = Ubr14bL11F()

ubr14b_l11u := union{Ubr14bX:int, Ubr14bY:float}

Ubr14bL11F(?Ubr14bU:ubr14b_l11u = ubr14b_l11u.Ubr14bX(0)):int = 0

# union data override before, as written
ubr15a_l12b := class{Ubr15aD:?ubr15a_l12u = false}

ubr15a_l12d := class(ubr15a_l12b){Ubr15aD<override>:?ubr15a_l12u = option{ubr15a_l12u.Ubr15aX(1)}}

ubr15a_l12u := union{Ubr15aX:int, Ubr15aY:float}

# union data override before, in the other order
ubr15b_l12u := union{Ubr15bX:int, Ubr15bY:float}

ubr15b_l12d := class(ubr15b_l12b){Ubr15bD<override>:?ubr15b_l12u = option{ubr15b_l12u.Ubr15bX(1)}}

ubr15b_l12b := class{Ubr15bD:?ubr15b_l12u = false}

# level on parametric union, as written
ubr16a_k5s := scoped{Ubr16aK5M}

ubr16a_k5p<ubr16a_k5s>(ubr16a_t:type) := union{Ubr16aA:ubr16a_t, Ubr16aB:void}

Ubr16aK5M := module:
    Ubr16aK5X:?ubr16a_k5p(int) = false

# level on union with module class payload, as written
ubr17a_k6s := scoped{Ubr17aK6M}

ubr17a_k6u<ubr17a_k6s> := union{Ubr17aX:int, Ubr17aY:?(Ubr17aK6M.ubr17a_k6c)}

Ubr17aK6M := module:
    ubr17a_k6c<public> := class<computes>{Ubr17aU:?ubr17a_k6u = false}

# level on union variant use, as written
ubr18a_k8s := scoped{Ubr18aK8M}

ubr18a_k8u<ubr18a_k8s> := union{Ubr18aX:int, Ubr18aY:float}

Ubr18aK8M := module:
    Ubr18aK8F(Ubr18aU:ubr18a_k8u):int = case(Ubr18aU) { ubr18a_k8u.Ubr18aX(Ubr18aN:int) => Ubr18aN; _ => 0 }

# parametric union with level payload class, as written
ubr19a_k12s := scoped{Ubr19aK12M}

Ubr19aK12M := module:
    ubr19a_k12c<public> := class<ubr19a_k12s>{}

ubr19a_k12p(ubr19a_t:type) := union{Ubr19aA:ubr19a_t, Ubr19aB:?(Ubr19aK12M.ubr19a_k12c)}

Ubr19aK12X:?ubr19a_k12p(int) = false
