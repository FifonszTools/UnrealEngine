# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Variants of unions as functions, each program in two orders: a variant held in a local and called, a parameter default made by a variant, and an array of variants called in a loop

# variant as function value, as written
vf1a_e4u := union{Vf1aA:int, Vf1aB:float}

Vf1aE4F():vf1a_e4u =
    Vf1aG := vf1a_e4u.Vf1aA
    Vf1aG(1)

# variant as function value, in the other order
Vf1bE4F():vf1b_e4u =
    Vf1bG := vf1b_e4u.Vf1bA
    Vf1bG(1)

vf1b_e4u := union{Vf1bA:int, Vf1bB:float}

# parameter default made by variant, as written
vf2a_e5u := union{Vf2aA:int, Vf2aB:float}

Vf2aE5F(?Vf2aX:vf2a_e5u = vf2a_e5u.Vf2aA(1)):vf2a_e5u = Vf2aX

Vf2aE5G():vf2a_e5u = Vf2aE5F()

# parameter default made by variant, in the other order
Vf2bE5G():vf2b_e5u = Vf2bE5F()

Vf2bE5F(?Vf2bX:vf2b_e5u = vf2b_e5u.Vf2bA(1)):vf2b_e5u = Vf2bX

vf2b_e5u := union{Vf2bA:int, Vf2bB:float}

# array of variants as functions, as written
vf3a_e8u := union{Vf3aA:int, Vf3aB:int}

Vf3aE8F():[]vf3a_e8u =
    Vf3aFs := array{vf3a_e8u.Vf3aA, vf3a_e8u.Vf3aB}
    for (Vf3aF : Vf3aFs) { Vf3aF(1) }

# array of variants as functions, in the other order
Vf3bE8F():[]vf3b_e8u =
    Vf3bFs := array{vf3b_e8u.Vf3bA, vf3b_e8u.Vf3bB}
    for (Vf3bF : Vf3bFs) { Vf3bF(1) }

vf3b_e8u := union{Vf3bA:int, Vf3bB:int}
