# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The qualifier of a member of a parametric class: the class itself, by the name of the function, in a class of its own and in one below an instance. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

qpm_base(t:type) := class:
    (qpm_base:)QpmGet(X:t):t = X
    (qpm_base:)QpmValue:int = 1

qpm_derived(t:type) := class(qpm_base(t)):
    (qpm_derived:)QpmOwn():int = 2

qpm_plain := class(qpm_base(int)):
    (qpm_plain:)QpmOwn():int = 3

# A `castable_subtype`, `concrete_subtype` or `castable_concrete_subtype` call as the value of a definition of a module: a type alias, used as a type, by another alias, in a module and with the module as its qualifier.

cst_plain := class{}
cst_class<public> := class<castable>{}
cst_concrete<public> := class<concrete>:
    CstField:int = 0
cst_both := class<concrete><castable>{}

cst_castable := castable_subtype(cst_class)
cst_of_plain := castable_subtype(cst_plain)
cst_concrete_alias := concrete_subtype(cst_concrete)
cst_both_alias := castable_concrete_subtype(cst_both)
cst_again := cst_castable

cst_module<public> := module:
    cst_inner<public> := castable_subtype(cst_class)
    (cst_module:)cst_qualified<public> := concrete_subtype(cst_concrete)

CstTake(T:cst_castable):cst_castable = T
CstInner:cst_module.cst_inner = cst_class
CstQualified:cst_module.cst_qualified = cst_concrete
CstMake(T:cst_concrete_alias):cst_concrete = T{}
CstAgain(T:cst_again):cst_castable = T
CstOfPlain:cst_of_plain = cst_plain
CstBoth:cst_both_alias = cst_both
