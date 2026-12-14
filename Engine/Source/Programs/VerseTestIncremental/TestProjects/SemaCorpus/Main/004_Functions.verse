# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Module-level functions with a return type. Every fact `semacompare Main` lists of this file is expected to be `same`.

# Signatures with the default effects
Plain(X:int):int = X
Several(X:int, Y:float, Z:logic):int = X
NoParams():int = 0
ReturnsTuple(X:int):tuple(int, float) = (X, 1.0)
OptionFn(X:?int, Y:[]int, Z:[int]float):void = {}
TupleParam(T:tuple(int, float), X:int):int = X
Overload(X:int):int = X
Overload(X:float):float = X

# Effects
FxTransacts(X:int)<transacts>:int = X
FxComputes(X:int)<computes>:int = X
FxReads()<reads>:void = {}
FxWrites()<writes>:void = {}
FxAllocates()<allocates>:void = {}
FxWritesAllocates()<writes><allocates>:void = {}
FxReadsWrites()<reads><writes>:void = {}
FxDecidesTransacts(X:int)<decides><transacts>:int = X
FxComputesDecides(X:int)<computes><decides>:int = X
FxSuspends()<suspends>:void = {}
FxSuspendsTransacts()<suspends><transacts>:void = {}
FxPredicts()<predicts>:void = {}
FxClosed(X:int)<closed><computes>:int = X
FxDecidesOnly(X:int)<decides>:int = X

# Named parameters and defaults
NamedNoDefault(?A:int):int = A
NamedDefault(?A:int = 1):int = A
Mixed(X:int, ?Y:int = 1):int = X
TwoNamed(?A:int = 1, ?B:int):int = A

# Parameter shapes
Unnamed(:int, :float):void = {}
NestedTupleParam((A:int, B:int), C:int):int = A
TakesFunctionDecl(G(:int)<transacts>:int, X:int):int = G(X)
TakesFunction(F:int->int):int = F(1)
NamedFn(?F:int->int):int = 0
ReturnsFn():type{_(:int):int} = Plain

# Extension methods
(X:int).Foo():int = X
(X:int).Bar(Y:int)<transacts>:int = Y
fn_base := class{N:int = 0}
(B:fn_base).GetN():int = B.N

# Explicit type parameters
Explicit(T:type, X:T):T = X
TypeParamOnly(T:type):int = 0
SubtypeParam(T:subtype(fn_base)):int = 0
Castable(T:castable_subtype(fn_base)):int = 0

# Types that name a type variable of the function
ArrayOfT(T:type, X:[]T):[]T = X
TupleOfT(T:type, X:tuple(T, int)):T = X(0)
OptionOfT(T:type, X:?T):?T = X
ArrowOfT(T:type, F:T->T, X:T):T = F(X)
MapOfT(T:subtype(comparable), X:[T]int):int = 0
FnTypeOfT(T:type, F:type{_(:T):T}):int = 0
FnDeclOfT(T:type, G(:T):T):int = 0
TwoTypeParams(T:type, U:type, X:T, Y:U):tuple(T, U) = (X, Y)
SubtypeOfT(T:type, U:subtype(T)):int = 0

# Function types with type parameters of their own
InnerTypeParam(F:type{_(T:type, :T):T}):int = 0
GenericFn:type{_(T:type, :T):T} = Explicit
TwoGenericFns:tuple(type{_(T:type, :T):T}, type{_(T:type, :T):T}) = (Explicit, Explicit)

# Type variables of a `where`
Identity(X:t where t:type):t = X
Bounded(X:t where t:subtype(comparable)):t = X
ArrayOf(X:[]t where t:type):[]t = X
TwoVars(X:t, Y:u where t:type, u:type):t = X
VarBound(X:t, Y:u where t:type, u:subtype(t)):t = X
WhereFirst(X:u, Y:t where t:type, u:subtype(t)):u = X
BoundFirst(X:u where u:subtype(t), t:type):u = X
SubBase(X:t where t:subtype(fn_base)):t = X
CastableVar(X:t where t:castable_subtype(fn_base)):t = X
FnOfVar(G:type{_():r} where r:type):void = {}
MixedParams(T:type, X:t where t:type):t = X
(X:t where t:type).ExtWhere():t = X

# Parametric types
fn_box(t:type) := class:
    Value:t
fn_pair(t:type, u:type) := class{A:t, B:u}
fn_cbox(t:subtype(comparable)) := class{V:t}
fn_pstruct(t:type) := struct{V:t}
fn_pinterface(t:type) := interface{Get():t}
fn_concrete_box(t:type) := class<concrete>{V:int = 0}
fn_castable := class<castable>{}
fn_derived_box(t:type) := class(fn_castable){V:int = 0}
fn_converges_box(t:type)<converges> := class{V:int = 0}

# Instances of parametric types
BoxUse:?fn_box(int) = false
PairUse:?fn_pair(int, float) = false
BoxArray:[]fn_box(int) = array{}
fn_box_alias := fn_box(int)
BoxAliasUse:?fn_box_alias = false
BoxOfClass:?fn_box(fn_base) = false
BoxOfBox:?fn_box(fn_box(int)) = false
BoxOfArray:?fn_box([]int) = false
BoxOfAny:?fn_box(any) = false
BoxOfType:?fn_box(type) = false
BoxOfFn:?fn_box(int->fn_base) = false
BoxParamNoUse(B:fn_box(int)):int = 0
BoxParam(B:fn_box(int)):int = B.Value
BoxReturn(X:int):fn_box(int) = fn_box(int){Value := X}
BoxOfVar(C:fn_box(t) where t:type):t = C.Value
UsesBefore(C:fn_box(t), X:t where t:type):t = X
MakeBox(T:type, X:T):fn_box(T) = fn_box(T){Value := X}
BoxOfTuple(C:fn_box(tuple())):int = 0
BoxOfClassParam(C:fn_box(fn_base)):int = 0

# Review 2: a variable of a `where` used before its type, bounds that name each other
ExplicitBound(T:type, X:u where u:subtype(T)):int = 0
LaterBound(X:t, Y:u where t:subtype(u), u:type):int = 0
EachOther(X:t where t:subtype(u), u:subtype(t)):int = 0
OwnBound(X:t where t:subtype(t)):int = 0
TwoUses(X:t, Y:t where t:type):t = X
ArrayOfBounded(X:[]t where t:subtype(comparable)):int = 0
VoidBound(X:t where t:subtype(void)):int = 0
FnParamOfVar(G(:t):t where t:type):int = 0
FnTypeOfVar(X:type{_(:t):t} where t:type):int = 0

# A parametric class whose body names its parameter and no instance of itself
fn_maybe(t:type) := class{V:?t = false}
MaybeUse:?fn_maybe(int) = false
BoxOfFalse:?fn_box(false) = false
