# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Case arms that name an instance of a parametric union, each program in two orders of its definitions: the argument is int, two arguments, a struct, an enumeration, an array of a class, a union that holds the instance, and a parametric union that holds itself

# case arm names instance of int, as written
cai1a_c1p(cai1a_t:type) := union{Cai1aA:cai1a_t, Cai1aB:void}

Cai1aC1F(Cai1aX:cai1a_c1p(int)):int = case(Cai1aX) { cai1a_c1p(int).Cai1aA(Cai1aN:int) => Cai1aN; _ => 0 }

# case arm names instance of int, in the other order
Cai1bC1F(Cai1bX:cai1b_c1p(int)):int = case(Cai1bX) { cai1b_c1p(int).Cai1bA(Cai1bN:int) => Cai1bN; _ => 0 }

cai1b_c1p(cai1b_t:type) := union{Cai1bA:cai1b_t, Cai1bB:void}

# case arm names instance of two arguments, as written
cai2a_c2p(cai2a_t:type, cai2a_u:type) := union{Cai2aA:cai2a_t, Cai2aB:cai2a_u}

Cai2aC2F(Cai2aX:cai2a_c2p(int, float)):int = case(Cai2aX) { cai2a_c2p(int, float).Cai2aA(Cai2aN:int) => Cai2aN; cai2a_c2p(int, float).Cai2aB(Cai2aG:float) => 0 }

# case arm names instance of two arguments, in the other order
Cai2bC2F(Cai2bX:cai2b_c2p(int, float)):int = case(Cai2bX) { cai2b_c2p(int, float).Cai2bA(Cai2bN:int) => Cai2bN; cai2b_c2p(int, float).Cai2bB(Cai2bG:float) => 0 }

cai2b_c2p(cai2b_t:type, cai2b_u:type) := union{Cai2bA:cai2b_t, Cai2bB:cai2b_u}

# case arm names instance of struct, as written
cai3a_c3p(cai3a_t:type) := union{Cai3aA:cai3a_t, Cai3aB:void}

cai3a_c3s := struct{}

Cai3aC3F(Cai3aX:cai3a_c3p(cai3a_c3s)):int = case(Cai3aX) { cai3a_c3p(cai3a_c3s).Cai3aA(Cai3aC:cai3a_c3s) => 1; _ => 0 }

# case arm names instance of struct, in the other order
Cai3bC3F(Cai3bX:cai3b_c3p(cai3b_c3s)):int = case(Cai3bX) { cai3b_c3p(cai3b_c3s).Cai3bA(Cai3bC:cai3b_c3s) => 1; _ => 0 }

cai3b_c3s := struct{}

cai3b_c3p(cai3b_t:type) := union{Cai3bA:cai3b_t, Cai3bB:void}

# case arm names instance of enum, as written
cai4a_c4p(cai4a_t:type) := union{Cai4aA:cai4a_t, Cai4aB:void}

cai4a_c4e := enum{cai4a_x, cai4a_y}

Cai4aC4F(Cai4aX:cai4a_c4p(cai4a_c4e)):int = case(Cai4aX) { cai4a_c4p(cai4a_c4e).Cai4aA(Cai4aC:cai4a_c4e) => 1; _ => 0 }

# case arm names instance of enum, in the other order
Cai4bC4F(Cai4bX:cai4b_c4p(cai4b_c4e)):int = case(Cai4bX) { cai4b_c4p(cai4b_c4e).Cai4bA(Cai4bC:cai4b_c4e) => 1; _ => 0 }

cai4b_c4e := enum{cai4b_x, cai4b_y}

cai4b_c4p(cai4b_t:type) := union{Cai4bA:cai4b_t, Cai4bB:void}

# case arm names instance of array of class, as written
cai5a_c5p(cai5a_t:type) := union{Cai5aA:cai5a_t, Cai5aB:void}

cai5a_c5c := class<unique>{}

Cai5aC5F(Cai5aX:cai5a_c5p([]cai5a_c5c)):int = case(Cai5aX) { cai5a_c5p([]cai5a_c5c).Cai5aA(Cai5aC:[]cai5a_c5c) => 1; _ => 0 }

# case arm names instance of array of class, in the other order
Cai5bC5F(Cai5bX:cai5b_c5p([]cai5b_c5c)):int = case(Cai5bX) { cai5b_c5p([]cai5b_c5c).Cai5bA(Cai5bC:[]cai5b_c5c) => 1; _ => 0 }

cai5b_c5c := class<unique>{}

cai5b_c5p(cai5b_t:type) := union{Cai5bA:cai5b_t, Cai5bB:void}

# case arm names instance of union that holds instance, as written
cai6a_c6p(cai6a_t:type) := union{Cai6aA:cai6a_t, Cai6aB:void}

cai6a_c6u := union{Cai6aM:int, Cai6aN:?cai6a_c6p(cai6a_c6u)}

Cai6aC6F(Cai6aX:cai6a_c6p(cai6a_c6u)):int = case(Cai6aX) { cai6a_c6p(cai6a_c6u).Cai6aA(Cai6aC:cai6a_c6u) => 1; _ => 0 }

# case arm names instance of union that holds instance, in the other order
Cai6bC6F(Cai6bX:cai6b_c6p(cai6b_c6u)):int = case(Cai6bX) { cai6b_c6p(cai6b_c6u).Cai6bA(Cai6bC:cai6b_c6u) => 1; _ => 0 }

cai6b_c6u := union{Cai6bM:int, Cai6bN:?cai6b_c6p(cai6b_c6u)}

cai6b_c6p(cai6b_t:type) := union{Cai6bA:cai6b_t, Cai6bB:void}

# case arm over parametric union that holds itself, as written
cai7a_c7p(cai7a_t:type) := union{Cai7aA:cai7a_t, Cai7aB:?cai7a_c7p(cai7a_t)}

Cai7aC7F(Cai7aX:cai7a_c7p(int)):int = case(Cai7aX) { cai7a_c7p(int).Cai7aA(Cai7aN:int) => Cai7aN; cai7a_c7p(int).Cai7aB(Cai7aO:?cai7a_c7p(int)) => 0 }

# case arm over parametric union that holds itself, in the other order
Cai7bC7F(Cai7bX:cai7b_c7p(int)):int = case(Cai7bX) { cai7b_c7p(int).Cai7bA(Cai7bN:int) => Cai7bN; cai7b_c7p(int).Cai7bB(Cai7bO:?cai7b_c7p(int)) => 0 }

cai7b_c7p(cai7b_t:type) := union{Cai7bA:cai7b_t, Cai7bB:?cai7b_c7p(cai7b_t)}
