# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Unions that hold each other, classes and structs, and instances of parametric types, each program in two orders of its definitions

# unions direct, as written
urg1a_ua := union{Urg1aX:int, Urg1aY:urg1a_ub}

urg1a_ub := union{Urg1aZ:float, Urg1aW:urg1a_ua}

Urg1aA1Use:urg1a_ua = urg1a_ua.Urg1aY(urg1a_ub.Urg1aW(urg1a_ua.Urg1aX(1)))

# unions direct, in the other order
Urg1bA1Use:urg1b_ua = urg1b_ua.Urg1bY(urg1b_ub.Urg1bW(urg1b_ua.Urg1bX(1)))

urg1b_ub := union{Urg1bZ:float, Urg1bW:urg1b_ua}

urg1b_ua := union{Urg1bX:int, Urg1bY:urg1b_ub}

# union class default, as written
urg2a_ua := union{Urg2aX:int, Urg2aY:urg2a_ca}

urg2a_ca := class<computes>{Urg2aU:urg2a_ua = urg2a_ua.Urg2aX(0)}

Urg2aA2Use:urg2a_ua = urg2a_ua.Urg2aY(urg2a_ca{})

# union class default, in the other order
Urg2bA2Use:urg2b_ua = urg2b_ua.Urg2bY(urg2b_ca{})

urg2b_ca := class<computes>{Urg2bU:urg2b_ua = urg2b_ua.Urg2bX(0)}

urg2b_ua := union{Urg2bX:int, Urg2bY:urg2b_ca}

# union class data, as written
urg3a_ca := class<computes>{Urg3aU:urg3a_ua = Urg3aA3D}

Urg3aA3D:urg3a_ua = urg3a_ua.Urg3aX(1)

urg3a_ua := union{Urg3aX:int, Urg3aY:urg3a_ca}

# union class data, in the other order
urg3b_ua := union{Urg3bX:int, Urg3bY:urg3b_ca}

Urg3bA3D:urg3b_ua = urg3b_ua.Urg3bX(1)

urg3b_ca := class<computes>{Urg3bU:urg3b_ua = Urg3bA3D}

# union struct, as written
urg4a_ua := union{Urg4aX:int, Urg4aY:urg4a_sa}

urg4a_sa := struct<computes>{Urg4aU:?urg4a_ua = false}

Urg4aA4Use:urg4a_ua = urg4a_ua.Urg4aY(urg4a_sa{})

# union struct, in the other order
Urg4bA4Use:urg4b_ua = urg4b_ua.Urg4bY(urg4b_sa{})

urg4b_sa := struct<computes>{Urg4bU:?urg4b_ua = false}

urg4b_ua := union{Urg4bX:int, Urg4bY:urg4b_sa}

# union parametric super, as written
urg5a_ua := union{Urg5aX:int, Urg5aY:urg5a_ca}

urg5a_pa(urg5a_t:type) := class{Urg5aV:?urg5a_t = false}

urg5a_ca := class(urg5a_pa(urg5a_ua)){}

# union parametric super, in the other order
urg5b_ca := class(urg5b_pa(urg5b_ua)){}

urg5b_pa(urg5b_t:type) := class{Urg5bV:?urg5b_t = false}

urg5b_ua := union{Urg5bX:int, Urg5bY:urg5b_ca}

# union persistable, as written
urg6a_ua := union<persistable>{Urg6aX:int, Urg6aY:urg6a_sb}

urg6a_sb := struct<persistable>{Urg6aU:?urg6a_ua = false}

# union persistable, in the other order
urg6b_sb := struct<persistable>{Urg6bU:?urg6b_ua = false}

urg6b_ua := union<persistable>{Urg6bX:int, Urg6bY:urg6b_sb}

# union super ring, as written
urg7a_ua := union{Urg7aX:int, Urg7aY:urg7a_cb}

urg7a_cb := class(urg7a_cc){}

urg7a_cc := class{Urg7aU:?urg7a_ua = false}

# union super ring, in the other order
urg7b_cc := class{Urg7bU:?urg7b_ua = false}

urg7b_cb := class(urg7b_cc){}

urg7b_ua := union{Urg7bX:int, Urg7bY:urg7b_cb}

# unions class three, as written
urg8a_ua := union{Urg8aX:int, Urg8aY:?urg8a_ub}

urg8a_ub := union{Urg8aZ:urg8a_cc, Urg8aW:void}

urg8a_cc := class{Urg8aU:?urg8a_ua = false; Urg8aV:urg8a_ub = urg8a_ub.Urg8aW()}

# unions class three, in the other order
urg8b_cc := class{Urg8bU:?urg8b_ua = false; Urg8bV:urg8b_ub = urg8b_ub.Urg8bW()}

urg8b_ub := union{Urg8bZ:urg8b_cc, Urg8bW:void}

urg8b_ua := union{Urg8bX:int, Urg8bY:?urg8b_ub}

# union in own instance, as written
urg9a_pa(urg9a_t:type) := union{Urg9aA:urg9a_t, Urg9aB:void}

urg9a_q := union{Urg9aN:urg9a_pa(urg9a_q), Urg9aM:int}

# union in own instance, in the other order
urg9b_q := union{Urg9bN:urg9b_pa(urg9b_q), Urg9bM:int}

urg9b_pa(urg9b_t:type) := union{Urg9bA:urg9b_t, Urg9bB:void}

# union in own instance option, as written
urg10a_pa(urg10a_t:type) := union{Urg10aA:urg10a_t, Urg10aB:void}

urg10a_q := union{Urg10aN:?urg10a_pa(urg10a_q), Urg10aM:int}

# union in own instance option, in the other order
urg10b_q := union{Urg10bN:?urg10b_pa(urg10b_q), Urg10bM:int}

urg10b_pa(urg10b_t:type) := union{Urg10bA:urg10b_t, Urg10bB:void}

# union in own class instance, as written
urg11a_pc(urg11a_t:type) := class{Urg11aA:?urg11a_t = false}

urg11a_q := union{Urg11aN:urg11a_pc(urg11a_q), Urg11aM:int}

# union in own class instance, in the other order
urg11b_q := union{Urg11bN:urg11b_pc(urg11b_q), Urg11bM:int}

urg11b_pc(urg11b_t:type) := class{Urg11bA:?urg11b_t = false}

# class in own union instance, as written
urg12a_pa(urg12a_t:type) := union{Urg12aA:urg12a_t, Urg12aB:void}

urg12a_c := class{Urg12aN:?urg12a_pa(urg12a_c) = false}

# class in own union instance, in the other order
urg12b_c := class{Urg12bN:?urg12b_pa(urg12b_c) = false}

urg12b_pa(urg12b_t:type) := union{Urg12bA:urg12b_t, Urg12bB:void}

# union instance of instance, as written
urg13a_pa(urg13a_t:type) := union{Urg13aA:urg13a_t, Urg13aB:void}

Urg13aE5Use:?urg13a_pa(urg13a_pa(int)) = false

# union instance of instance, in the other order
Urg13bE5Use:?urg13b_pa(urg13b_pa(int)) = false

urg13b_pa(urg13b_t:type) := union{Urg13bA:urg13b_t, Urg13bB:void}

# union in own instance use, as written
urg14a_pa(urg14a_t:type) := union{Urg14aA:urg14a_t, Urg14aB:void}

urg14a_q := union{Urg14aN:urg14a_pa(urg14a_q), Urg14aM:int}

Urg14aE6Q:?urg14a_q = false

# union in own instance use, in the other order
Urg14bE6Q:?urg14b_q = false

urg14b_q := union{Urg14bN:urg14b_pa(urg14b_q), Urg14bM:int}

urg14b_pa(urg14b_t:type) := union{Urg14bA:urg14b_t, Urg14bB:void}

# parametric union plain union ring, as written
urg15a_pa(urg15a_t:type) := union{Urg15aA:urg15a_t, Urg15aB:?urg15a_ub}

urg15a_ub := union{Urg15aC:int, Urg15aD:?urg15a_pa(int)}

Urg15aG5Use:?urg15a_pa(float) = false

# parametric union plain union ring, in the other order
Urg15bG5Use:?urg15b_pa(float) = false

urg15b_ub := union{Urg15bC:int, Urg15bD:?urg15b_pa(int)}

urg15b_pa(urg15b_t:type) := union{Urg15bA:urg15b_t, Urg15bB:?urg15b_ub}

# union variance, as written
urg16a_pa(urg16a_t:type) := union{Urg16aA:urg16a_t, Urg16aB:[]urg16a_pa(urg16a_t)}

Urg16aG8F(Urg16aA:urg16a_pa(int)):urg16a_pa(comparable) = Urg16aA

Urg16aG8G(Urg16aA:?urg16a_pa(int)):?urg16a_pa(comparable) = Urg16aA

# union variance, in the other order
Urg16bG8G(Urg16bA:?urg16b_pa(int)):?urg16b_pa(comparable) = Urg16bA

Urg16bG8F(Urg16bA:urg16b_pa(int)):urg16b_pa(comparable) = Urg16bA

urg16b_pa(urg16b_t:type) := union{Urg16bA:urg16b_t, Urg16bB:[]urg16b_pa(urg16b_t)}

# function payload, as written
urg17a_pa(urg17a_t:type) := union{Urg17aF:urg17a_pa(urg17a_t)->urg17a_t, Urg17aV:urg17a_t}

Urg17aB6G(Urg17aP:urg17a_pa(int)):int = 0

Urg17aB6Use:urg17a_pa(int) = urg17a_pa(int).Urg17aF(Urg17aB6G)

# function payload, in the other order
Urg17bB6Use:urg17b_pa(int) = urg17b_pa(int).Urg17bF(Urg17bB6G)

Urg17bB6G(Urg17bP:urg17b_pa(int)):int = 0

urg17b_pa(urg17b_t:type) := union{Urg17bF:urg17b_pa(urg17b_t)->urg17b_t, Urg17bV:urg17b_t}

# override through union, as written
urg18a_cb := class<computes>:
    Urg18aF()<computes>:urg18a_ua = urg18a_ua.Urg18aX(1)

urg18a_cc := class<computes>(urg18a_cb):
    Urg18aF<override>()<computes>:urg18a_ua = urg18a_ua.Urg18aY(urg18a_cc{})

urg18a_ua := union{Urg18aX:int, Urg18aY:urg18a_cc}

# override through union, in the other order
urg18b_ua := union{Urg18bX:int, Urg18bY:urg18b_cc}

urg18b_cc := class<computes>(urg18b_cb):
    Urg18bF<override>()<computes>:urg18b_ua = urg18b_ua.Urg18bY(urg18b_cc{})

urg18b_cb := class<computes>:
    Urg18bF()<computes>:urg18b_ua = urg18b_ua.Urg18bX(1)

# typed data in member, as written
Urg19aH14D:urg19a_ua = urg19a_ua.Urg19aX(1)

urg19a_ca := class<computes>{Urg19aU:urg19a_ua = Urg19aH14D}

urg19a_ua := union{Urg19aX:int, Urg19aY:?urg19a_ca}

# typed data in member, in the other order
urg19b_ua := union{Urg19bX:int, Urg19bY:?urg19b_ca}

urg19b_ca := class<computes>{Urg19bU:urg19b_ua = Urg19bH14D}

Urg19bH14D:urg19b_ua = urg19b_ua.Urg19bX(1)

# case over union ring, as written
urg20a_ua := union{Urg20aX:int, Urg20aY:urg20a_ub}

urg20a_ub := union{Urg20aZ:float, Urg20aW:?urg20a_ua}

Urg20aH17F(Urg20aU:urg20a_ua):int = case(Urg20aU) { urg20a_ua.Urg20aX(Urg20aN:int) => Urg20aN; urg20a_ua.Urg20aY(Urg20aV:urg20a_ub) => Urg20aH17G(Urg20aV) }

Urg20aH17G(Urg20aV:urg20a_ub):int = case(Urg20aV) { urg20a_ub.Urg20aW(Urg20aO:?urg20a_ua) => 1; _ => 0 }

# case over union ring, in the other order
Urg20bH17G(Urg20bV:urg20b_ub):int = case(Urg20bV) { urg20b_ub.Urg20bW(Urg20bO:?urg20b_ua) => 1; _ => 0 }

Urg20bH17F(Urg20bU:urg20b_ua):int = case(Urg20bU) { urg20b_ua.Urg20bX(Urg20bN:int) => Urg20bN; urg20b_ua.Urg20bY(Urg20bV:urg20b_ub) => Urg20bH17G(Urg20bV) }

urg20b_ub := union{Urg20bZ:float, Urg20bW:?urg20b_ua}

urg20b_ua := union{Urg20bX:int, Urg20bY:urg20b_ub}
