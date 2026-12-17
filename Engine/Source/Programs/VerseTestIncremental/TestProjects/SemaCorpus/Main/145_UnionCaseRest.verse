# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Patterns of a `case` whose bindings have a type former as annotation, a `case` over a value that is no union, variants
# under variants, and payloads of two patterns of a variant that are compared as expressions.

ucr_u := union{A : int, B : string, C : void}
ucr_f := union{A : []int, B : ?int, C : [string]int}
ucr_w := union{U : ucr_u, V : void}
ucr_q(t:type) := union{Some : t, None : void}
ucr_x := union{U : ucr_q(int), V : void}
ucr_n := union{N : int, V : void}
ucr_l := union{L : logic, V : void}
ucr_s := union{A : []int, V : void}
ucr_o := union{N : ?int, T : tuple(int, int), M : [int]int, V : void}

# A value that is no union: a pattern that is a call of a variant is a value, and a definition in an arm is one of the function
UcrOverComparable(X:comparable):int =
    case(X):
        ucr_u.A(1) =>
            Y := 2
            Y
UcrOverAny(X:any):int =
    case(X):
        ucr_u.A(1) => (Y := 2)
UcrOverInt(X:int):int =
    case(X):
        1 => (Y := 2)
        2 => (W := 3)
        _ => 5

# The same name bound in several arms, and annotations that are type formers
UcrSameName(X:ucr_u):int =
    case(X):
        ucr_u.A(N : int) => N
        ucr_u.B(N : string) => N.Length
        ucr_u.C() => 0
UcrFormers(X:ucr_f):int =
    case(X):
        ucr_f.A(P : []int) => P.Length
        ucr_f.B(P : ?int) => 1
        ucr_f.C(P : [string]int) => P.Length
UcrLocals(X:ucr_u):int =
    Y := case(X):
        ucr_u.A(N : int) => N
        ucr_u.B(S : string) => S.Length
        ucr_u.C() => 0
    Z : ?[]int = false
    Y

# A variant as the payload of a variant
UcrNested(X:ucr_w):int =
    case(X):
        ucr_w.U(ucr_u.A(1)) => 1
        ucr_w.U(ucr_u.A(2)) => 2
        ucr_w.U(ucr_u.B("b")) => 3
        ucr_w.U(Whole : ucr_u) => 4
        ucr_w.V() => 5
UcrNestedInstance(X:ucr_x):int =
    case(X):
        ucr_x.U(ucr_q(int).Some(1)) => 1
        ucr_x.U(ucr_q(int).None()) => 2
        ucr_x.U(Whole : ucr_q(int)) => 4
        ucr_x.V() => 5

# Payloads that differ in a number, a name, an operator or the nodes under them
UcrFlag : logic = true
UcrIf(U:ucr_n):int =
    case(U):
        ucr_n.N(if (UcrFlag?) then 1 else 2) => 1
        ucr_n.N(if (UcrFlag?) then 1 else 3) => 2
        _ => 0
UcrBlock(U:ucr_n):int =
    case(U):
        ucr_n.N(block{X := 1; X}) => 1
        ucr_n.N(block{X := 2; X}) => 2
        ucr_n.N(block{Y := 1; Y}) => 3
        _ => 0
UcrNamedFunction(?A:int = 0, ?B:int = 0)<computes>:int = A + B
UcrNamed(U:ucr_n):int =
    case(U):
        ucr_n.N(UcrNamedFunction(?A := 1)) => 1
        ucr_n.N(UcrNamedFunction(?B := 1)) => 2
        ucr_n.N(UcrNamedFunction(?A := 1, ?B := 1)) => 3
        ucr_n.N(UcrNamedFunction(?B := 1, ?A := 2)) => 4
        _ => 0
UcrLogic(U:ucr_l):int =
    case(U):
        ucr_l.L(logic{1 = 1}) => 1
        ucr_l.L(logic{1 = 2}) => 2
        ucr_l.L(logic{1 <> 1}) => 3
        _ => 0
UcrArray(U:ucr_s):int =
    case(U):
        ucr_s.A(array{1, 2}) => 1
        ucr_s.A(array{1, 3}) => 2
        ucr_s.A(array{1}) => 3
        ucr_s.A(array{}) => 4
        _ => 0
UcrCalleeF(X:int)<computes>:int = X
UcrCalls(U:ucr_n):int =
    case(U):
        ucr_n.N(UcrCalleeF(1)) => 1
        ucr_n.N(UcrCalleeF(2)) => 2
        ucr_n.N(1 + 2) => 4
        ucr_n.N(1 - 2) => 5
        ucr_n.N(-1) => 6
        _ => 0
UcrFormerValues(U:ucr_o):int =
    case(U):
        ucr_o.N(option{1}) => 1
        ucr_o.N(option{2}) => 2
        ucr_o.T((1, 2)) => 4
        ucr_o.T((2, 1)) => 5
        ucr_o.M(map{1 => 2}) => 6
        ucr_o.M(map{2 => 1}) => 7
        _ => 0
ucr_c := class<final>:
    var X : int = 0
    Pick(U:ucr_n)<transacts>:int =
        case(U):
            ucr_n.N(block{set X = 1; X}) => 1
            ucr_n.N(block{set X += 1; X}) => 2
            ucr_n.N(X) => 3
            _ => 0

# A parametric union with a variant of the union itself, named with the union's own type parameters

ucr_selfr(t:type) := union{Cons : t, Rec : ucr_selfr(t)}
ucr_selfl(t:type) := union{Leaf : t, Opt : ?ucr_selfl(t), Arr : []ucr_selfl(t), Nil : void}
ucr_selfw(t:type, u:type) := union{A : t, B : u, Rec : ucr_selfw(t, u)}

UcrRec(X:ucr_selfr(int)):void = {}
UcrRec(X:ucr_selfr(string)):void = {}
UcrRecSum(Z:ucr_selfr(int)):int =
    case(Z):
        ucr_selfr(int).Cons(N : int) => N
        ucr_selfr(int).Rec(R : ucr_selfr(int)) => UcrRecSum(R)
UcrRecSame(X:ucr_selfr(int)):ucr_selfr(int) = X
UcrRecWider(X:ucr_selfr(int)):ucr_selfr(rational) = X
UcrRecCons : ucr_selfr(int) = ucr_selfr(int).Cons(1)
UcrRecKeys : [ucr_selfr(int)]int = map{}
UcrRecEqual(X:ucr_selfr(int), Y:ucr_selfr(int))<decides><transacts>:ucr_selfr(int) = X = Y
UcrListNil : ucr_selfl(int) = ucr_selfl(int).Nil()
UcrListDepth(Z:ucr_selfl(int)):int =
    case(Z):
        ucr_selfl(int).Leaf(N : int) => N
        ucr_selfl(int).Opt(O : ?ucr_selfl(int)) => 1
        ucr_selfl(int).Arr(A : []ucr_selfl(int)) => A.Length
        ucr_selfl(int).Nil() => 0
UcrPairA : ucr_selfw(int, string) = ucr_selfw(int, string).A(1)
UcrPair(Z:ucr_selfw(int, string)):int =
    case(Z):
        ucr_selfw(int, string).A(N : int) => N
        ucr_selfw(int, string).B(S : string) => S.Length
        ucr_selfw(int, string).Rec(R : ucr_selfw(int, string)) => UcrPair(R)
