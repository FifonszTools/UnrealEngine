# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Overloads told apart by unions written after them: two unions, a union and int, two methods on unions that hold each other, and two functions that differ in their number of parameters, each program in two orders of its definitions

# overloads two unions before, as written
Ovu1aN1F(Ovu1aX:ovu1a_n1a):int = 0

Ovu1aN1F(Ovu1aX:ovu1a_n1b):int = 1

ovu1a_n1a := union{Ovu1aP:int, Ovu1aQ:float}

ovu1a_n1b := union{Ovu1aR:int, Ovu1aS:float}

# overloads two unions before, in the other order
ovu1b_n1b := union{Ovu1bR:int, Ovu1bS:float}

ovu1b_n1a := union{Ovu1bP:int, Ovu1bQ:float}

Ovu1bN1F(Ovu1bX:ovu1b_n1b):int = 1

Ovu1bN1F(Ovu1bX:ovu1b_n1a):int = 0

# overloads union and int, as written
Ovu2aN3F(Ovu2aX:ovu2a_n3a):int = 0

Ovu2aN3F(Ovu2aX:int):int = 1

ovu2a_n3a := union{Ovu2aP:int, Ovu2aQ:float}

# overloads union and int, in the other order
ovu2b_n3a := union{Ovu2bP:int, Ovu2bQ:float}

Ovu2bN3F(Ovu2bX:int):int = 1

Ovu2bN3F(Ovu2bX:ovu2b_n3a):int = 0

# methods overloaded on unions, as written
ovu3a_n5c := class{Ovu3aF(Ovu3aX:ovu3a_n5a):int = 0; Ovu3aF(Ovu3aX:ovu3a_n5b):int = 1}

ovu3a_n5a := union{Ovu3aP:int, Ovu3aQ:?ovu3a_n5b}

ovu3a_n5b := union{Ovu3aR:int, Ovu3aS:?ovu3a_n5a}

# methods overloaded on unions, in the other order
ovu3b_n5b := union{Ovu3bR:int, Ovu3bS:?ovu3b_n5a}

ovu3b_n5a := union{Ovu3bP:int, Ovu3bQ:?ovu3b_n5b}

ovu3b_n5c := class{Ovu3bF(Ovu3bX:ovu3b_n5a):int = 0; Ovu3bF(Ovu3bX:ovu3b_n5b):int = 1}

# overloads parametric instances same, as written
Ovu4aN6F(Ovu4aX:ovu4a_n6p(int)):int = 0

Ovu4aN6F(Ovu4aX:ovu4a_n6p(int), Ovu4aY:int):int = 1

ovu4a_n6p(ovu4a_t:type) := union{Ovu4aA:ovu4a_t, Ovu4aB:void}

# overloads parametric instances same, in the other order
ovu4b_n6p(ovu4b_t:type) := union{Ovu4bA:ovu4b_t, Ovu4bB:void}

Ovu4bN6F(Ovu4bX:ovu4b_n6p(int), Ovu4bY:int):int = 1

Ovu4bN6F(Ovu4bX:ovu4b_n6p(int)):int = 0
