# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Constructor functions: a function marked `<constructor>` with no return type, whose body is an archetype of a class, and its calls. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

ctor_base := class:
    Property1:int
    Property2:int = 0

ctor_derived := class(ctor_base):
    Property3:int

ctor_leaf := class(ctor_derived):
    Property4:int = 4

# Declared: the return type is the class of the archetype
CtorMakeBase<constructor>(Arg:int) := ctor_base:
    Property1 := Arg

# With braces and no parameters
CtorMakeDefault<constructor>() := ctor_base{Property1 := 1}

# With a named parameter that has a default
CtorMakeNamed<constructor>(?Arg:int = 3) := ctor_base:
    Property1 := Arg

# With effects
ctor_pure := class<computes>:
    Value:int
CtorMakeComputes<constructor>(Arg:int)<computes> := ctor_pure:
    Value := Arg
CtorMakeDecides<constructor>(Arg:int)<transacts><decides> := ctor_base:
    Property1 := Arg > 0

# Overloaded
CtorMakeEither<constructor>(Arg:int) := ctor_base:
    Property1 := Arg
CtorMakeEither<constructor>(Arg:float) := ctor_base:
    Property1 := 0

# Called to make an instance: as a local, a typed local, a return value and the object of a member
CtorCall():int =
    X := CtorMakeBase(1)
    X.Property1

CtorCallTyped():ctor_base =
    X:ctor_base = CtorMakeBase(1)
    CtorMakeBase(X.Property1)

CtorCallMember():int = CtorMakeDefault().Property2

CtorCallNamed():void =
    CtorMakeNamed()
    CtorMakeNamed(?Arg := 4)

CtorCallDecides()<decides><transacts>:ctor_base = CtorMakeDecides[1]

CtorCallEither():void =
    CtorMakeEither(1)
    CtorMakeEither(1.0)

# Called inside an archetype: the constructor of the super class gives the members the super class has
CtorDelegate():ctor_derived =
    ctor_derived:
        Property3 := 3
        CtorMakeBase<constructor>(1)

# Called inside the archetype of another constructor: of the super class, and of the same class
CtorMakeDerived<constructor>(A:int, B:int) := ctor_derived:
    Property3 := B
    CtorMakeBase<constructor>(A)

CtorMakeOther<constructor>() := ctor_base:
    Property2 := 5
    CtorMakeBase<constructor>(3)

CtorMakeLeaf<constructor>(A:int) := ctor_leaf:
    CtorMakeDerived<constructor>(A, A)

CtorMakeOverload<constructor>(A:float) := ctor_base:
    CtorMakeEither<constructor>(A)

# In a method of a class
ctor_user := class:
    Member:int = 2
    Make():ctor_base = CtorMakeBase(Member)

# In a module, and of one
ctor_module := module:
    ctor_inner<public> := class:
        Value<public>:int
    CtorMakeInner<constructor><public>(Arg:int) := ctor_inner:
        Value := Arg
CtorCallInner():int = ctor_module.CtorMakeInner(2).Value

# Public: the digest has it with the class as its return type
ctor_public<public> := class<computes>:
    Value<public>:int
CtorMakePublic<constructor><public>(Arg:int, ?Other:int = 2)<computes> := ctor_public:
    Value := Arg + Other
