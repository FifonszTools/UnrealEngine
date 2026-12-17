# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Attributes with arguments on the members of a parametric class: a call and an archetype, analyzed in the scope of the function of the type.

@attribscope_data @attribscope_function
dp_note<public> := class<computes>(attribute):
    Text<public>:string = ""
    Count<public>:int = 0

DpNote<public><constructor>(Text:string)<computes> := dp_note{Text := Text}

DpCount<public>:int = 3

dp_box<public>(t:type) := class:
    @DpNote("on data of a parametric class")
    Value<public>:t

    @dp_note{Text := "on a method", Count := 1}
    Get<public>():t = Value

    @DpNote("on a var")
    var Uses<public>:int = 0

    # Data of the module, named from the function of the type
    @dp_note{Count := DpCount}
    Named<public>:int = 0

dp_source<public>(t:type) := interface:
    @DpNote("on a method of a parametric interface")
    Next<public>():?t

dp_pair<public>(t:type, u:type) := struct:
    @dp_note{Text := "on a field"}
    First<public>:t
    @DpNote("on the second field")
    Second<public>:u

# In a class below an instance
dp_int_box<public> := class(dp_box(int)):
    @DpNote("below an instance")
    More<public>:int = 0
