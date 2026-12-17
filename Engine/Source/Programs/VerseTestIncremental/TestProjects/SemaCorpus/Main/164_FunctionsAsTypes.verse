# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Functions where a type is written. Data that is a closed function is a value domain: the data defined with it takes what
# the function takes and is of what it returns. A variant of a union that is not called is such a function too, here of a
# local: the digest generator of the legacy compiler does not write a member with one.

fat_u := union{N : int, S : string, V : void}

FatMake : type{_(:int)<converges><closed>:fat_u} = fat_u.N
FatMade : FatMake = 3
FatUse():fat_u = FatMade
fat_d := class{FatInside : FatMake = 4}
FatOfClass(D:fat_d):fat_u = D.FatInside
fat_s := struct{FatField : FatMake = 5}
FatOfStruct(S:fat_s):fat_u = S.FatField

FatLocal():fat_u =
    L : fat_u.S = "d"
    L

FatLocalData():fat_u =
    L : FatMake = 6
    L
