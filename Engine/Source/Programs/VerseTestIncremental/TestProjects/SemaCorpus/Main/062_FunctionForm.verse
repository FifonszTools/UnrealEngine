# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The form and the effects of a function definition: a function with no body where there may be one, `converges` where there is no body, `suspends` and `decides` each without the other. Every definition here is valid, beside each rule of the checks: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

# A function with no body: of an abstract class and of an interface, with type variables too, and one that overrides and still has none
ff_abstract := class<abstract>{FfNoBody():void, FfNoBodyDecides()<transacts><decides>:int, FfNoBodyTypeVar(X:t where t:type):t}
ff_iface := interface{FfNoBody():void, FfNoBodySuspends()<suspends>:void}
ff_iface_type_var := interface{FfNoBodyTypeVar(X:t where t:type):t}
ff_still_abstract := class<abstract>(ff_abstract){FfNoBody<override>():void}
ff_impl := class(ff_iface):
    FfNoBody<override>():void = {}
    FfNoBodySuspends<override>()<suspends>:void = {}

# `converges` on a function with no body
ff_converges := class<abstract>{FfConverges()<converges>:int}
ff_converges_iface := interface{FfConverges()<converges>:int}

# `suspends` and `decides`, each without the other: of a module, of a class, of an interface and of what overrides
FfSuspends()<suspends>:void = {}
FfDecides()<decides><transacts>:void = {}
FfDecidesComputes()<decides><computes>:void = {}
FfSuspendsTransacts()<suspends><transacts>:void = {}
FfSuspendsComputes()<suspends><computes>:void = {}
ff_effects := class{FfMethodSuspends()<suspends>:void = {}, FfMethodDecides()<decides><transacts>:void = {}}
ff_effects_iface := interface{FfIfaceSuspends()<suspends>:void, FfIfaceDecides()<transacts><decides>:void}
ff_effects_under := class(ff_effects){FfMethodSuspends<override>()<suspends>:void = {}}

# A final method has a body
ff_final := class{FfFinal<final>():void = {}}

# As an extension method and in a `module{..}`
(X:int).FfExt():int = X
(X:int).FfExtSuspends()<suspends>:int = X
ff_module := module{FfInner():void = {}, FfInnerSuspends()<suspends>:void = {}}

# The methods of the class of a parametric type are as any
ff_box_abstract(t:type) := class<abstract>{FfMethod():void, FfMethodBody()<suspends>:void = {}}
ff_box_iface(t:type) := interface{FfMethod()<converges>:void}
