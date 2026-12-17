# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Methods of parametric classes and interfaces that have the name of extension methods: the two are overloads where
# their parameters are distinct, the class of the parametric type being the first parameter of the method.

mpe_c(t:type) := class:
    MpeRun(A:int):void = {}
    MpeTake(:t):void = {}
    MpeBoth(A:t, B:int):int = B

mpe_pair(t:type, u:type) := class:
    MpeTake(:t, :u):void = {}

mpe_face(t:type) := interface:
    MpeRun(A:int):void

mpe_plain := class:
    MpeRun(A:int):void = {}

mpe_sub := class(mpe_c(int)){}

# Another parameter type
(X:mpe_c(int)).MpeRun(A:float):void = {}
(X:mpe_face(int)).MpeRun(A:char):void = {}
(X:mpe_plain).MpeRun(A:float):void = {}
(X:mpe_sub).MpeRun(A:string):void = {}

# Another type on the left
(X:int).MpeRun(A:int):void = {}
(X:int).MpeTake(:int):void = {}
(X:float).MpeBoth(A:int, B:int):int = B

mpe_use():void =
    C := mpe_c(int){}
    C.MpeRun(1)
    C.MpeRun(1.0)
    C.MpeTake(2)
    mpe_pair(int, float){}.MpeTake(1, 2.0)
    1.MpeRun(2)
    1.MpeTake(3)
    mpe_sub{}.MpeRun("a")
    mpe_plain{}.MpeRun(1.0)
