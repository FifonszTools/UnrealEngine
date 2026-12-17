# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# `case`: over an int, an enumeration, a string, a logic and a char, with an arm for the rest (`_`) and with none, where the `case` fails; an enumeration with an arm for each enumerator, an open one, and one of a module. Then the value in each form, the arms in each form, and a `case` at each place of a body. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

case_color := enum:
    Red
    Green
    Blue

case_open := enum<open>:
    First
    Second

CaseLib := module:
    case_lib_e<public> := enum:
        On
        Off
    CaseLibInt<public>(X:int)<computes>:int = X

case_c := class:
    Field:int = 0
    Color:case_color = case_color.Red

    # The value is a field of the class
    Method():int =
        case (Field):
            0 => 1
            _ => 2

    # The value is a field of `Self`
    MethodSelf():int =
        case (Self.Color):
            case_color.Red => 1
            case_color.Green => 2
            case_color.Blue => 3

CaseWait()<suspends>:void = {}

CasePos(X:int)<decides><transacts>:int =
    X > 0

# Ints
# An int, with an arm for the rest
CaseInt(X:int):int =
    case (X):
        1 => 10
        2 => 20
        _ => 30

# An int, in braces
CaseIntBraces(X:int):int = case(X){ 1 => 10; 2 => 20; _ => 30 }

# With no arm for the rest, the `case` fails
CaseIntFails(X:int)<decides><transacts>:int =
    case (X):
        1 => 10
        2 => 20

# One arm, which fails
CaseIntOne(X:int)<decides><transacts>:int =
    case (X):
        42 => 101

# The rest alone
CaseRestOnly(X:int):int =
    case (X):
        _ => 30

# A negative int and a hexadecimal one
CaseIntForms(X:int):int =
    case (X):
        -1 => 1
        0x10 => 2
        _ => 3

# Enumerations
# Every enumerator has an arm
CaseEnumAll(X:case_color):int =
    case (X):
        case_color.Red => 1
        case_color.Green => 2
        case_color.Blue => 3

# Some enumerators and the rest
CaseEnumRest(X:case_color):int =
    case (X):
        case_color.Red => 1
        _ => 2

# Some enumerators and no arm for the rest: the `case` fails
CaseEnumFails(X:case_color)<decides><transacts>:int =
    case (X):
        case_color.Red => 1
        case_color.Blue => 3

# An open enumeration with an arm for the rest
CaseEnumOpen(X:case_open):int =
    case (X):
        case_open.First => 1
        case_open.Second => 2
        _ => 3

# An open enumeration with no arm for the rest: the `case` fails
CaseEnumOpenFails(X:case_open)<decides><transacts>:int =
    case (X):
        case_open.First => 1
        case_open.Second => 2

# The enumeration of a module
CaseEnumModule(X:CaseLib.case_lib_e):int =
    case (X):
        CaseLib.case_lib_e.On => 1
        CaseLib.case_lib_e.Off => 0

# The other values
# A string
CaseString(X:string):int =
    case (X):
        "a" => 1
        "b" => 2
        _ => 0

# A string, with no arm for the rest
CaseStringFails(X:string)<decides><transacts>:int =
    case (X):
        "a" => 1
        "" => 2

# A logic
CaseLogic(X:logic):int =
    case (X):
        true => 1
        false => 2
        _ => 3

# A logic, with no arm for the rest
CaseLogicFails(X:logic)<decides><transacts>:int =
    case (X):
        true => 1
        false => 2

# A char
CaseChar(X:char):int =
    case (X):
        'a' => 1
        'b' => 2
        _ => 3

# A char32
CaseChar32(X:char32):int =
    case (X):
        0u61 => 1
        _ => 3

# The value
# A call
CaseValueCall(X:int):int =
    case (CaseLib.CaseLibInt(X)):
        1 => 10
        _ => 30

# An operator
CaseValueOperator(X:int, Y:int):int =
    case (X + Y):
        1 => 10
        _ => 30

# A call that may fail
CaseValueFails(X:int)<decides><transacts>:int =
    case (CasePos[X]):
        1 => 10
        _ => 30

# A local
CaseValueLocal(X:int):int =
    Y := X * 2
    case (Y):
        2 => 1
        _ => 0

# The element of an array
CaseValueElement(Xs:[]int)<decides><transacts>:int =
    case (Xs[0]):
        1 => 10
        _ => 30

# The value of an option
CaseValueOption(X:?int)<decides><transacts>:int =
    case (X?):
        1 => 10
        _ => 30

# The arms
# A block each
CaseArmBlocks(X:int):int =
    case (X):
        1 =>
            Y := X + 1
            Y
        _ =>
            Z := X - 1
            Z

# Arms of several types: the result is what all of them are
CaseArmTypes(X:int):void =
    case (X):
        1 => 10
        2 => "two"
        _ => 3.0

# Arms that are an int and a float: the result is used
CaseArmJoin(X:int):comparable =
    case (X):
        1 => 10
        _ => 3.0

# An arm that returns
CaseArmReturn(X:int):int =
    case (X):
        1 => return 10
        _ => 0
    20

# An arm that may fail
CaseArmFails(X:int)<decides><transacts>:int =
    case (X):
        1 => CasePos[X]
        _ => 0

# An arm that suspends
CaseArmSuspends(X:int)<suspends>:void =
    case (X):
        1 => CaseWait()
        _ => {}

# An arm with a `case` in it
CaseNested(X:int, Y:case_color):int =
    case (X):
        1 =>
            case (Y):
                case_color.Red => 1
                _ => 2
        _ => 0

# Where a `case` is
# A statement whose result is not used
CaseStatement(X:int):void =
    case (X):
        1 => 10
        _ => 30
    X

# The value of a local
CaseLocal(X:int):int =
    Y := case (X):
        1 => 10
        _ => 30
    Y

# The argument of a call
CaseArgument(X:int):int =
    CaseLib.CaseLibInt(case(X){ 1 => 10; _ => 30 })

# The condition of an `if`, where it may fail
CaseInIf(X:int):int =
    if (Y := case(X){ 1 => 10; 2 => 20 }):
        Y
    else:
        0

# The body of a `for`
CaseInFor(Xs:[]int):[]int =
    for (X : Xs):
        case (X):
            1 => 10
            _ => 30

# A `loop` an arm breaks
CaseInLoop(X:int):void =
    loop:
        case (X):
            1 => break
            _ => {}
