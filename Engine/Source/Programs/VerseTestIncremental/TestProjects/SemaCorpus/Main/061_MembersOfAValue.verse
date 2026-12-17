# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Members of a value, `X.Member` and `X.Method(..)`, in a function body and in a value: of a class, an interface, a struct and an instance of a parametric class; a member a class inherits and one it overrides; a member of a class of another module and of package Digest (Digest/Digest.digest.verse); a `var` member read and set; a method called, and one that is not, which is a value; `(super:)` on the function being defined; `Self.Member`. `semacompare Main` lists no glitch of this file, and every fact, identifier and expression line it lists of it is expected to be `same`.

# A class: its data, its methods, and what it reads of itself through `Self` and through another instance
mv_c := class:
    D:int = 1
    var V:int = 2
    P<protected>:int = 3
    Hidden<private>:int = 4
    M():int = 5
    N(A:int):int = A
    O(A:int):int = A
    O(A:float):float = A
    Own():int = Self.D
    OwnCall():int = Self.N(Self.D)
    OwnVar()<transacts>:int = Self.V
    SetOwn()<transacts>:void = set Self.V = 6
    OwnPrivate():int = Self.Hidden
    Other(X:mv_c):int = X.Hidden

MvData(X:mv_c):int = X.D
MvCall(X:mv_c):int = X.M()
MvArgument(X:mv_c):int = X.N(X.D)
MvOverloadInt(X:mv_c):int = X.O(1)
MvOverloadFloat(X:mv_c):float = X.O(1.0)
MvQualified(X:mv_c):int = X.(mv_c:)D
MvParenthesized(X:mv_c):int = (X).D
MvOperands(X:mv_c, Y:mv_c):int = X.D - Y.D

# A `var` member read and set
MvVarRead(X:mv_c)<transacts>:int = X.V
MvVarSet(X:mv_c)<transacts>:void = set X.V = X.D
MvVarBoth(X:mv_c)<transacts>:void = set X.V = X.V - 1

# A method that is not called is a value, bound to the instance
MvBound(X:mv_c):int =
    F := X.N
    F(1)
MvBoundResult(X:mv_c):type{_():int} = X.M
MvBoundIgnored(X:mv_c):int =
    X.M
    0

# The context is a local, a `var` local, a member and the result of a call
mv_holder := class:
    C:mv_c
    S:mv_s
    Get(X:mv_c):mv_c = X
MvLocal(X:mv_c):int =
    Y := X
    Y.D
MvVarLocal(X:mv_c)<transacts>:int =
    var Y:mv_c = X
    set Y.V = 7
    Y.D
MvChain(X:mv_holder):int = X.C.D
MvCallResult(X:mv_holder, Y:mv_c):int = X.Get(Y).D
MvCallChain(X:mv_holder, Y:mv_c):int = X.Get(Y).N(8)

# A member the class inherits, and one it overrides: `(super:)` names what the function being defined overrides
mv_d := class(mv_c):
    E:int = 9
    M<override>():int = (super:)M()
    N<override>(A:int):int = (super:)N(A) - 1
    ReadProtected():int = Self.P
    ReadInherited():int = Self.D
MvInherited(X:mv_d):int = X.D
MvInheritedCall(X:mv_d):int = X.O(1)
MvOverriding(X:mv_d):int = X.M()
MvOverridingArgument(X:mv_d):int = X.N(X.E)
MvBaseQualified(X:mv_d):int = X.(mv_c:)D
MvInheritedSet(X:mv_d)<transacts>:void = set X.V = X.E
mv_e := class(mv_d):
    M<override>():int = (super:)M()
MvInheritedTwice(X:mv_e):int = X.D

# An interface, and a class that implements it
mv_i := interface:
    IM():int
    ID:int
    IB():int = 10
    IOwn():int = Self.ID
mv_impl := class(mv_i):
    IM<override>():int = 11
    ID<override>:int = 12
    IB<override>():int = (super:)IB()
MvInterface(X:mv_i):int = X.IM()
MvInterfaceData(X:mv_i):int = X.ID
MvInterfaceBody(X:mv_i):int = X.IB()
MvImplementation(X:mv_impl):int = X.IM()
MvImplementationData(X:mv_impl):int = X.ID
MvInterfaceQualified(X:mv_impl):int = X.(mv_i:)IM()

# A struct
mv_s := struct:
    SD:int = 1
    SF:float = 1.0
MvStruct(X:mv_s):int = X.SD
MvStructFloat(X:mv_s):float = X.SF
MvStructChain(X:mv_holder):int = X.S.SD

# An instance of a parametric class: the type of a member has the arguments of the instance
mv_p(t:type) := class:
    PD:?t = false
    var PV:?t = false
    PM(A:t):?t = false
mv_pi(t:type) := interface:
    PIM(A:t):?t
mv_pair(t:type, u:type) := class:
    Both:tuple(t, u)
mv_q := class(mv_p(int)){}
mv_r(u:type) := class(mv_p(u)){}
MvInstance(X:mv_p(int)):?int = X.PD
MvInstanceCall(X:mv_p(int)):?int = X.PM(1)
MvInstanceFloat(X:mv_p(float)):?float = X.PM(1.0)
MvInstanceVar(X:mv_p(float))<transacts>:?float = X.PV
MvInstanceSet(X:mv_p(int))<transacts>:void = set X.PV = false
MvInstanceBound(X:mv_p(int)):?int =
    F := X.PM
    F(1)
MvInstanceInherited(X:mv_q):?int = X.PD
MvInstanceInheritedCall(X:mv_q):?int = X.PM(2)
MvInstanceThrough(X:mv_r(float)):?float = X.PD
MvInstanceInterface(X:mv_pi(int)):?int = X.PIM(1)
MvInstancePair(X:mv_pair(int, float)):tuple(int, float) = X.Both

# A member of a class of another module, and of a class of package Digest
mv_mod := module:
    mv_mc<public> := class:
        MD<public>:int = 1
        var MV<public>:int = 2
        MM<public>():int = 3
MvModule(X:mv_mod.mv_mc):int = X.MD
MvModuleCall(X:mv_mod.mv_mc):int = X.MM()
MvModuleVar(X:mv_mod.mv_mc)<transacts>:void = set X.MV = X.MD
MvPackage(X:digest_class):int = X.Field
MvPackageStruct(X:digest_struct):int = X.X
MvPackageInterface(X:digest_interface):void = X.Method()
MvPackageCall(X:digest_var_class):int = X.DigestMethod()
MvPackageVar(X:digest_var_class)<transacts>:int = X.DigestVar
MvPackageVarSet(X:digest_var_class)<transacts>:void = set X.DigestVar = 1
MvPackageChain(X:digest_holder):int = X.HeldClass.Field
MvPackageStructChain(X:digest_holder):int = X.HeldStruct.X

# In a value: of data of a module, and in the default of a member
MvValue:int = DigestClassData.Field
mv_v := class:
    FromData:int = DigestClassData.Field

# A member of an instance whose type has an instance of a parametric class or struct in it: the type of the member is that instance, with the arguments of the context
mv_ps(t:type) := struct:
    PSD:t
mv_n(u:type) := class:
    NP:mv_p(u)
    NI:mv_p(int)
    NT:tuple(mv_p(u), int)
    var NV:mv_p(u)
    NS:mv_ps(u)
MvNested(X:mv_n(int)):mv_p(int) = X.NP
MvNestedMember(X:mv_n(int)):?int = X.NP.PD
MvNestedFixed(X:mv_n(float)):?int = X.NI.PD
MvNestedTuple(X:mv_n(int)):tuple(mv_p(int), int) = X.NT
MvNestedVar(X:mv_n(int))<transacts>:?int = X.NV.PD
MvNestedStruct(X:mv_n(int)):int = X.NS.PSD
