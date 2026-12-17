# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Values of parametric unions: a variant of an instance made, and where the value goes.

puv_option(t:type) := union{Some : t, None : void}
puv_either(a:type, b:type) := union{L : a, R : b}
puv_pair(t:type) := union{Pair : tuple(t, t), Nil : void}
puv_contra(t:type) := union{F : t->int}
puv_open(t:type) := union<open>{Some : t, None : void}

# A variant of an instance made, with and without a payload
PuvSome():puv_option(int) = puv_option(int).Some(1)
PuvNone():puv_option(int) = puv_option(int).None()
PuvLeft():puv_either(int, float) = puv_either(int, float).L(1)
PuvRight():puv_either(int, float) = puv_either(int, float).R(1.5)
PuvPair():puv_pair(float) = puv_pair(float).Pair(1.0, 2.0)

# A wider instance takes the value of a narrower one
PuvWider():puv_option(rational) = puv_option(int).Some(1)
PuvComparable():puv_option(comparable) = puv_option(int).Some(1)

# The value as an argument, as the value of a definition and of a local
PuvTake(U:puv_option(int)):void = {}
PuvGive():void = PuvTake(puv_option(int).Some(2))
PuvData : puv_option(float) = puv_option(float).Some(1.5)
PuvLocal():puv_option(int) =
    X := puv_option(int).Some(3)
    X
PuvTyped():puv_option(int) =
    X : puv_option(int) = puv_option(int).None()
    X

# Nested instances
PuvNested():puv_option(puv_option(int)) = puv_option(puv_option(int)).Some(puv_option(int).Some(1))

# A payload that is a function
PuvInt(P:int):int = P
PuvContra():puv_contra(int) = puv_contra(int).F(PuvInt)

# An instance by an alias
puv_int_option := puv_option(int)
PuvAlias():puv_int_option = puv_int_option.Some(4)

# The union of a function of a type variable
PuvOf(X:t where t:type):puv_option(t) = puv_option(t).Some(X)
PuvOfInt():puv_option(int) = PuvOf(1)

# The join of two instances
PuvJoin(Z:logic):puv_option(rational) = if (Z?) then puv_option(int).Some(1) else puv_option(rational).None()
