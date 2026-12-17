# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# `spawn`, `sync`, `race`, `rush` and `branch`: `spawn` of a coroutine call, whose task is a value; `sync` and the tuple of its results, with a scope for each expression; `race` and `rush` and the join of their results; `branch` of one expression and of a block. Then each in other control flow and at each place of a body. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

ConcInt(X:int)<suspends>:int = X

ConcFloat()<suspends>:float = 1.0

ConcVoid()<suspends>:void = {}

conc_c := class:
    Field:int = 0

    Method()<suspends>:int = Field

    # A method spawned from a method
    Start():void =
        spawn{Method()}

    # The results of two methods
    Both()<suspends>:tuple(int, int) =
        sync:
            Method()
            Method()

# `spawn` of a coroutine call, from a function that does not suspend
ConcSpawn():void =
    spawn{ConcInt(1)}

ConcSpawnColon():void =
    spawn:
        ConcInt(2)

# The task of a `spawn` is a value
ConcSpawnLocal():void =
    T := spawn{ConcInt(1)}
    T

ConcSpawnMethod():void =
    C := conc_c{}
    spawn{C.Method()}

ConcSpawnSuspends()<suspends>:int =
    spawn{ConcVoid()}
    ConcInt(1)

# `sync`: the tuple of the results
ConcSync()<suspends>:tuple(int, float) =
    sync:
        ConcInt(1)
        ConcFloat()

ConcSyncBraces()<suspends>:tuple(int, int) = sync{ConcInt(1); ConcInt(2)}

# Nothing is required of a `sync` whose result is not used
ConcSyncVoid()<suspends>:void =
    sync:
        ConcInt(1)
        ConcVoid()

ConcSyncThree()<suspends>:int =
    Results := sync:
        ConcInt(1)
        ConcInt(2)
        ConcInt(3)
    Results(0) + Results(2)

# Each expression of a `sync` has a scope of its own
ConcSyncBlocks()<suspends>:tuple(int, int) =
    sync:
        block:
            A := ConcInt(1)
            A + 1
        block:
            B := ConcInt(2)
            B + 1

ConcSyncLocals()<suspends>:void =
    sync:
        A := ConcInt(1)
        B := ConcInt(2)

# `race`: the join of the results
ConcRace()<suspends>:int =
    race:
        ConcInt(1)
        ConcInt(2)

ConcRaceJoin()<suspends>:comparable =
    race:
        ConcInt(1)
        ConcFloat()

ConcRaceVoid()<suspends>:void =
    race:
        ConcVoid()
        block:
            ConcInt(1)
            ConcVoid()

ConcRaceLoop()<suspends>:void =
    race:
        loop:
            ConcVoid()
        ConcVoid()

# `rush`
ConcRush()<suspends>:int =
    rush:
        ConcInt(1)
        ConcInt(2)

ConcRushThree()<suspends>:void =
    rush:
        ConcVoid()
        ConcInt(1)
        ConcFloat()

# `branch`: one expression, and a block of several
ConcBranch()<suspends>:void =
    branch:
        ConcInt(1)
    ConcVoid()

ConcBranchBlock()<suspends>:void =
    branch:
        A := ConcInt(1)
        ConcInt(A)
    ConcVoid()

ConcBranchBraces()<suspends>:void =
    branch{ConcVoid()}
    ConcVoid()

# In other control flow
ConcInIf(B:logic)<suspends>:int =
    if (B?):
        race{ConcInt(1); ConcInt(2)}
    else:
        rush{ConcInt(3); ConcInt(4)}

ConcInLoop()<suspends>:void =
    loop:
        sync{ConcVoid(); ConcVoid()}
        race{ConcVoid(); ConcVoid()}
        break

ConcInFor()<suspends>:void =
    for (X : array{1, 2}):
        sync{ConcInt(X); ConcInt(X)}

ConcNested()<suspends>:tuple(int, int) =
    sync:
        race:
            ConcInt(1)
            ConcInt(2)
        rush:
            ConcInt(3)
            ConcInt(4)

ConcBranchInSync()<suspends>:void =
    sync:
        block:
            branch{ConcVoid()}
            ConcVoid()
        ConcVoid()

# As an argument, a value and what is assigned
ConcArgument()<suspends>:int = ConcInt(race{ConcInt(1); ConcInt(2)})

ConcDefinition()<suspends>:int =
    X:int = race{ConcInt(1); ConcInt(2)}
    X

ConcSet()<suspends>:int =
    var X:int = 0
    set X = rush{ConcInt(1); ConcInt(2)}
    X

ConcReturn()<suspends>:int =
    return race{ConcInt(1); ConcInt(2)}

# What is async under a macro: an `if` over `B?`, an array, and an element of a `sync`
ConcIfQuery(B:logic)<suspends>:void =
    sync{if (B?) {ConcInt(1)} else {ConcInt(2)}; ConcInt(3)}

ConcRaceIfQuery(B:logic)<suspends>:void =
    race{if (B?) {ConcInt(1)}; ConcInt(2)}

ConcSyncArray()<suspends>:void =
    sync{array{ConcInt(1)}; ConcInt(2)}

ConcBranchElement()<suspends>:void =
    branch{sync{ConcInt(1); ConcInt(2)}(0)}
