# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The nearest valid shapes of the rings of types: type aliases and signatures that name each other and end, so that no definition depends on itself. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

# A chain of aliases that ends, and data of the first
tr_chain_a := ?tr_chain_b
tr_chain_b := ?tr_chain_c
tr_chain_c := []int
TrChain:?tr_chain_a = false

# Aliases that name one alias twice, and one that two others name
tr_twice := tuple(tr_chain_c, tr_chain_c)
tr_shared_a := ?tr_twice
tr_shared_b := []tr_twice
TrSharedA:?tr_shared_a = false
TrSharedB:?tr_shared_b = false

# A class and an alias of it that a member of the class names: the type of a member is no part of the alias
tr_linked := class:
    Next:?tr_linked_alias = false
tr_linked_alias := tr_linked
TrLinked:?tr_linked_alias = false

# Functions whose signatures name an alias of a function type and each other's aliases, which end
tr_fn_type := type{_(:int):int}
tr_fn_option := ?tr_fn_type
TrFnParam(G:tr_fn_type):int = 0
TrFnReturn(X:int):tr_fn_option = false
TrFnBoth(G:tr_fn_option, H:type{_(:tr_fn_type):tr_fn_option}):tr_fn_option = false

# A `where` bound that is an alias of a class
tr_bound_base := class{}
tr_bound_al := tr_bound_base
TrBound(X:t where t:subtype(tr_bound_al)):void = {}

# Across two modules: the alias of one names that of the other, which ends, and the same of two signatures
tr_mod_a := module:
    using{tr_mod_b}
    tr_mod_first<public> := ?tr_mod_second
    TrModF<public>(X:tr_mod_second):tr_mod_first = false
tr_mod_b := module:
    tr_mod_second<public> := ?int
    TrModG<public>(X:tr_mod_second):tr_mod_second = X
TrMod:?tr_mod_a.tr_mod_first = false

# The class of a parametric type whose member names an alias of an instance of another parametric type, in a value
# domain and in the signature of a method: what the members name does not lead back to the function
tr_item(t:type) := class{W:?t = false}
tr_items := tr_item(int)
tr_holder(t:type) := class<abstract>:
    V:?t = false
    Held:?tr_items = false
    Take(X:?tr_items):?t
tr_held := tr_holder(tr_items)
TrHeld:?tr_held = false
