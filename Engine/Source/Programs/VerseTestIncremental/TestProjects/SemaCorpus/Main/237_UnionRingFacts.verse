# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Unions that hold each other where a fact of one is asked through the ring, each program in two orders of its definitions: a ring of two unions as the key of a map and compared, a parametric union that holds itself as a key and compared, a ring through a unique class as a key, an instance of a sub class given as an instance of its super class, an instance of a union that holds itself given as an instance of any, a ring given as comparable and as any, and two instances joined by the arms of an if

# union ring as map key and compared, as written
Ucr1aS1M:[ucr1a_s1u]int = map{}

Ucr1aS1F(Ucr1aP:ucr1a_s1u, Ucr1aQ:ucr1a_s1u)<decides><transacts>:void = Ucr1aP = Ucr1aQ

ucr1a_s1u := union{Ucr1aA:?ucr1a_s1v, Ucr1aB:int}

ucr1a_s1v := union{Ucr1aX:?ucr1a_s1u, Ucr1aY:float}

# union ring as map key and compared, in the other order
ucr1b_s1v := union{Ucr1bX:?ucr1b_s1u, Ucr1bY:float}

ucr1b_s1u := union{Ucr1bA:?ucr1b_s1v, Ucr1bB:int}

Ucr1bS1F(Ucr1bP:ucr1b_s1u, Ucr1bQ:ucr1b_s1u)<decides><transacts>:void = Ucr1bP = Ucr1bQ

Ucr1bS1M:[ucr1b_s1u]int = map{}

# parametric union that holds itself as map key and compared, as written
Ucr2aS3M:[ucr2a_s3p(int)]int = map{}

Ucr2aS3F(Ucr2aP:ucr2a_s3p(int), Ucr2aQ:ucr2a_s3p(int))<decides><transacts>:void = Ucr2aP = Ucr2aQ

ucr2a_s3p(ucr2a_t:type) := union{Ucr2aA:ucr2a_t, Ucr2aB:?ucr2a_s3p(ucr2a_t)}

# parametric union that holds itself as map key and compared, in the other order
ucr2b_s3p(ucr2b_t:type) := union{Ucr2bA:ucr2b_t, Ucr2bB:?ucr2b_s3p(ucr2b_t)}

Ucr2bS3F(Ucr2bP:ucr2b_s3p(int), Ucr2bQ:ucr2b_s3p(int))<decides><transacts>:void = Ucr2bP = Ucr2bQ

Ucr2bS3M:[ucr2b_s3p(int)]int = map{}

# union ring through unique class as map key, as written
Ucr3aS5M:[ucr3a_s5u]int = map{}

ucr3a_s5c := class<unique>{Ucr3aX:?ucr3a_s5u = false}

ucr3a_s5u := union{Ucr3aA:ucr3a_s5c, Ucr3aB:void}

Ucr3aS5F(Ucr3aP:ucr3a_s5u, Ucr3aQ:ucr3a_s5u)<decides><transacts>:void = Ucr3aP = Ucr3aQ

# union ring through unique class as map key, in the other order
Ucr3bS5F(Ucr3bP:ucr3b_s5u, Ucr3bQ:ucr3b_s5u)<decides><transacts>:void = Ucr3bP = Ucr3bQ

ucr3b_s5u := union{Ucr3bA:ucr3b_s5c, Ucr3bB:void}

ucr3b_s5c := class<unique>{Ucr3bX:?ucr3b_s5u = false}

Ucr3bS5M:[ucr3b_s5u]int = map{}

# instance of sub class to instance of super class, as written
Ucr4aV1F(Ucr4aX:ucr4a_v1p(ucr4a_v1d)):ucr4a_v1p(ucr4a_v1c) = Ucr4aX

ucr4a_v1p(ucr4a_t:type) := union{Ucr4aA:ucr4a_t, Ucr4aB:void}

ucr4a_v1d := class(ucr4a_v1c){Ucr4aM:?ucr4a_v1p(ucr4a_v1d) = false}

ucr4a_v1c := class{}

# instance of sub class to instance of super class, in the other order
ucr4b_v1c := class{}

ucr4b_v1d := class(ucr4b_v1c){Ucr4bM:?ucr4b_v1p(ucr4b_v1d) = false}

ucr4b_v1p(ucr4b_t:type) := union{Ucr4bA:ucr4b_t, Ucr4bB:void}

Ucr4bV1F(Ucr4bX:ucr4b_v1p(ucr4b_v1d)):ucr4b_v1p(ucr4b_v1c) = Ucr4bX

# instance of ring union to instance of any, as written
Ucr5aV3F(Ucr5aX:ucr5a_v3p(int)):ucr5a_v3p(any) = Ucr5aX

ucr5a_v3p(ucr5a_t:type) := union{Ucr5aA:ucr5a_t, Ucr5aB:?ucr5a_v3p(ucr5a_t)}

# instance of ring union to instance of any, in the other order
ucr5b_v3p(ucr5b_t:type) := union{Ucr5bA:ucr5b_t, Ucr5bB:?ucr5b_v3p(ucr5b_t)}

Ucr5bV3F(Ucr5bX:ucr5b_v3p(int)):ucr5b_v3p(any) = Ucr5bX

# union ring to comparable and any, as written
Ucr6aV5F(Ucr6aX:ucr6a_v5u):comparable = Ucr6aX

Ucr6aV5G(Ucr6aX:ucr6a_v5u):any = Ucr6aX

ucr6a_v5u := union{Ucr6aA:?ucr6a_v5v, Ucr6aB:int}

ucr6a_v5v := union{Ucr6aX:?ucr6a_v5u, Ucr6aY:float}

# union ring to comparable and any, in the other order
ucr6b_v5v := union{Ucr6bX:?ucr6b_v5u, Ucr6bY:float}

ucr6b_v5u := union{Ucr6bA:?ucr6b_v5v, Ucr6bB:int}

Ucr6bV5G(Ucr6bX:ucr6b_v5u):any = Ucr6bX

Ucr6bV5F(Ucr6bX:ucr6b_v5u):comparable = Ucr6bX

# two instances joined, as written
Ucr7aV6F(Ucr7aB:logic, Ucr7aX:ucr7a_v6p(int), Ucr7aY:ucr7a_v6p(float)):ucr7a_v6p(any) = if (Ucr7aB?) then Ucr7aX else Ucr7aY

ucr7a_v6p(ucr7a_t:type) := union{Ucr7aA:ucr7a_t, Ucr7aB:void}

# two instances joined, in the other order
ucr7b_v6p(ucr7b_t:type) := union{Ucr7bA:ucr7b_t, Ucr7bB:void}

Ucr7bV6F(Ucr7bB:logic, Ucr7bX:ucr7b_v6p(int), Ucr7bY:ucr7b_v6p(float)):ucr7b_v6p(any) = if (Ucr7bB?) then Ucr7bX else Ucr7bY
