# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Members of a class whose value domains and signatures name types alone, the class itself among them, and members named in bodies and default values of the class and of a class under it.

dfr_base := class:
    Count:int = 0
    Items:[]int = array{}
    Next:?dfr_base = false
    Table:[int]dfr_base = map{}
    Total(Extra:int):int = Count + Extra
    Link(Other:dfr_base):?dfr_base = Other.Next

dfr_derived := class(dfr_base):
    More:int = 1
    Other:?dfr_derived = false
    Sum():int = Total(More) + Count
    Pick(Index:int)<transacts><decides>:int = Items[Index]

dfr_struct := struct:
    First:int = 0
    Second:[]float = array{}

DfrUse(D:dfr_derived, S:dfr_struct):int = D.Sum() + D.Count + S.First
