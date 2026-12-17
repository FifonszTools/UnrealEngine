# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# The dependency check of a definition with an attribute that is a call: the call is no `available`, so the version the definition is available from is read from its other attributes, and what the call names is a dependency of the definition as what its type names is. `semacompare Attributes` lists no glitch of this file, and no `definition dependencies: not handled`.

using { /Verse.org/Native }

@attribscope_data @attribscope_function @attribscope_class
ac_note<public> := class<computes>(attribute):
    Text<public>:string = ""

AcNote<public><constructor>(Text:string)<computes> := ac_note:
    Text := Text

@available{MinUploadedAtFNVersion := 3000}
@attribscope_data @attribscope_function @attribscope_class
ac_late_note<public> := class<computes>(attribute):
    Text<public>:string = ""

@available{MinUploadedAtFNVersion := 3000}
AcLateNote<public><constructor>(Text:string)<computes> := ac_late_note:
    Text := Text

ac_base<public> := class<computes>:
    Value<public>:int = 0

@available{MinUploadedAtFNVersion := 3000}
ac_late_base<public> := class<computes>:
    Value<public>:int = 0

# A call beside no `available`: the definition is available from every version, as what it names is
@AcNote("a class")
ac_plain<public> := class(ac_base):
    @AcNote("a member")
    Held<public>:ac_base = ac_base{}

    @AcNote("a method")
    Get<public>():ac_base = Held

# A call beside an `available`, on either side of it: the version is the one written
@AcNote("before")
@available{MinUploadedAtFNVersion := 3000}
ac_late_before<public> := class(ac_late_base):
    @AcNote("a member")
    Held<public>:ac_late_base = ac_late_base{}

@available{MinUploadedAtFNVersion := 3000}
@AcNote("after")
ac_late_after<public> := class(ac_late_base):
    @AcNote("a method")
    Get<public>():ac_late_base = ac_late_base{}

# A call of a function that is available from a version, on a definition that is available from that version or a later one
@AcLateNote("the same version")
@available{MinUploadedAtFNVersion := 3000}
ac_noted_late<public> := class:
    Value<public>:int = 0

@available{MinUploadedAtFNVersion := 3100}
@AcLateNote("a later version")
AcNotedLater<public>():int = 0

@AcNote("data")
@available{MinUploadedAtFNVersion := 3000}
AcData<public>:ac_late_base = ac_late_base{}
