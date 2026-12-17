# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Functions with no return type and the classes that name them: a body that names a class whose member calls the function, a class over an instance whose member is the class, an alias of a call as a super type, a bound that is a class over an instance

# A function whose body is an option of a class that names the function
tfh_opt(t:type) := ?tfh_cls
tfh_cls := class:
    Next:tfh_opt(int) = false
TfhNext(C:tfh_cls)<decides><transacts>:tfh_cls = C.Next?

# A class function whose member is a class that is over an instance of it
tfh_base(t:type) := class:
    Value:t
    Child:?tfh_derived = false
tfh_derived := class(tfh_base(int)):
    Extra:int = 0
TfhChild(D:tfh_derived)<decides><transacts>:int = D.Child?.Value

# A function with no parameter, an alias of its call, and a class function over the alias
tfh_unit() := class:
    Value:int = 0
tfh_unit_alias := tfh_unit()
tfh_over(t:type) := class(tfh_unit_alias):
    Other:t
TfhValue(O:tfh_over(float)):int = O.Value

# A class function whose bound is a class over an instance of it
tfh_bounded(t:subtype(tfh_bound)) := class:
    Item:?t = false
tfh_bound := class:
    Me:?tfh_bounded(tfh_bound) = false
TfhItem(B:tfh_bound)<decides><transacts>:tfh_bound = B.Me?.Item?
