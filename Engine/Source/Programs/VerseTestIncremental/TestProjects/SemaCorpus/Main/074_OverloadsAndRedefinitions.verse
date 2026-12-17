# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Overloads and redefinitions: the conflicts of a function with the other definitions of its name, of the module of a `module{..}` definition, of a name with a qualifier, and of a member with what its class inherits. Every definition here is valid, beside each rule of the check: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

# Overloads whose parameters are distinct: by the type, by the number of parameters, an array, a tuple, two classes of which neither inherits from the other, an enumeration
rd_a := class<final>{}
rd_b := class<final>{}
rd_e := enum{rd_one, rd_other}
RdOver(X:int):int = X
RdOver(X:float):int = 0
RdOver(X:int, Y:int):int = X
RdOver(X:[]float):int = 0
RdOver(X:rd_a):int = 0
RdOver(X:rd_b):int = 0
RdOver(X:rd_e):int = 0
RdOver(X:logic, Y:tuple(int, int)):int = 0

# The methods of a class, a function of the module of their name, and a method of another class
rd_c := class{RdM(X:int):int = X, RdM(X:float):int = 0}
rd_c2 := class{RdM(X:int):int = X}
RdM(X:string):int = 0

# Extension methods of one name, and a method of that name
(X:int).RdExt():int = X
(X:float).RdExt():int = 0
rd_x := class{RdExt():int = 0}

# A method with the parameters of no inherited one, and a member named as one the class cannot access
rd_base := class{RdN(X:int):int = X, RdHidden<private>():int = 0, RdData<private>:int = 0}
rd_derived := class(rd_base){RdN(X:float):int = 0, RdHidden():int = 1, RdData:int = 1}

# A name with a qualifier in a module, beside a definition of the name in the module around: data, a function, a class, a module
RdQ:int = 2
RdQF(X:int):int = X
rd_qc := class{}
rd_qn := module{}
rd_m := module{(rd_m:)RdQ<public>:int = 1, (rd_m:)RdQF<public>(X:int):int = X, (rd_m:)rd_qc<public> := class{}, (rd_m:)rd_qn<public> := module{}}

# A name with a qualifier in a class and in an enumeration, beside a definition of the name in their module
rd_qclass := class{(rd_qclass:)RdQ:int = 0, (rd_qclass:)RdQF(X:float):int = 0}
rd_qenum := enum{(rd_qenum:)RdQ, (rd_qenum:)rd_qc, rd_three}

# Modules: one in a module of another name, modules of one name in two modules, a module named as one around it with its qualifier, and one named as a definition outside its module with its qualifier
rd_outer := module{rd_in<public> := module{RdDeep<public>:int = 0}}
rd_outer2 := module{rd_in<public> := module{}}
rd_nest := module{rd_k<public> := module{(rd_nest.rd_k:)rd_k<public> := module{}}}
rd_nest2 := module{(rd_nest2:)rd_outer<public> := module{}, (rd_nest2:)RdOver<public> := module{}}

# Overloads in a module, and a definition of the module around it with the name of one that has its qualifier
rd_parts := module{(rd_parts:)RdPartA<public>:int = 0, RdPartF<public>(X:int):int = X, RdPartB<public>:int = 0, RdPartF<public>(X:float):int = 0}
RdPartA:float = 0.0
