# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# The `block{..}` of a class: empty, after data, two of them, nested, an assignment to a `var` member, a call with `transacts` in a class with and without the specifier, a call and arithmetic in a `computes` class, a local, a class with a super class, a member with and without `Self`, an `if`, a call of a method, and a tuple. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

bc_empty := class{block{}}

bc_data := class{X:int = 1; block{}}

bc_two := class{X:int = 1; block{}; Y:int = 2; block{}}

bc_nested := class{block{block{}}}

bc_order := class:
    var M0:int = 0
    block{set M0 = 1}
    var M1:int = 0
    block{set M1 = M0 + 1}

BcTransacts()<transacts>:void = {}

BcComputes()<computes>:int = 1

bc_call := class{block{BcTransacts()}}

bc_call_transacts := class<transacts>{block{BcTransacts()}}

bc_computes := class<computes>{block{BcComputes()}}

bc_literal := class<computes>{block{1 + 2}}

bc_local := class{block{X:int = 1; X + 1}}

bc_sub := class(bc_empty){block{}}

bc_self := class{X:int = 1; block{Self.X}}

bc_member := class{X:int = 1; block{X}}

bc_if := class{X:int = 1; block{if (X > 0) {X} else {0}}}

bc_method := class:
    X:int = 1
    Get()<computes>:int = X
    block:
        Get()

bc_tuple := class{block{1, 2}}
