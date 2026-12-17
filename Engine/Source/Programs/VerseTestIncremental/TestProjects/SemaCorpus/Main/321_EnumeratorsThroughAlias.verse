# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

enumerators_through_alias := module:
    # The enumerators of an enumeration through a type alias of it and through an alias of the alias
    eta_aliases_uses_first := module:
        FirstColor:eta_color = eta_tint.Red
        PickNumber(X:eta_color):int =
            case(X):
                eta_tint.Red => 1
                eta_shade.Green => 2
                eta_color.Blue => 3
        SameColor(X:eta_color)<decides><transacts>:void =
            X = eta_shade.Blue
            eta_tint.Red <> eta_shade.Green
        AllColors():[]eta_color = array{eta_tint.Red, eta_shade.Green, eta_color.Blue}
        DefaultTint(?X:eta_tint = eta_shade.Green):eta_shade = X
        eta_shade := eta_tint
        eta_tint := eta_color
        eta_color := enum{Red, Green, Blue}

    eta_aliases_uses_last := module:
        eta_color := enum{Red, Green, Blue}
        eta_tint := eta_color
        eta_shade := eta_tint
        DefaultTint(?X:eta_tint = eta_shade.Green):eta_shade = X
        AllColors():[]eta_color = array{eta_tint.Red, eta_shade.Green, eta_color.Blue}
        SameColor(X:eta_color)<decides><transacts>:void =
            X = eta_shade.Blue
            eta_tint.Red <> eta_shade.Green
        PickNumber(X:eta_color):int =
            case(X):
                eta_tint.Red => 1
                eta_shade.Green => 2
                eta_color.Blue => 3
        FirstColor:eta_color = eta_tint.Red

    # An alias of an enumeration in a module, used with the module's name and by `using`, and in the members of a class
    eta_module_alias_uses_first := module:
        using{eta_kinds}
        StartState():eta_kinds.eta_state = eta_kinds.eta_phase.Idle
        NextState(S:eta_state):eta_phase =
            case(S):
                eta_phase.Idle => eta_phase.Busy
                eta_phase.Busy => eta_kinds.eta_phase.Done
                eta_phase.Done => eta_state.Idle
        eta_machine := class:
            Initial:eta_state = eta_phase.Idle
            var Current:eta_phase = eta_phase.Busy
            Names:[eta_state]int = map{eta_phase.Idle => 0, eta_phase.Done => 2}
            ResetState():void = set Current = eta_kinds.eta_phase.Idle
            DoneNumber()<decides><transacts>:int = Names[eta_phase.Done]
        eta_kinds := module:
            eta_phase<public> := eta_state
            eta_state<public> := enum{Idle, Busy, Done}

    eta_module_alias_uses_last := module:
        eta_kinds := module:
            eta_phase<public> := eta_state
            eta_state<public> := enum{Idle, Busy, Done}
        eta_machine := class:
            Initial:eta_state = eta_phase.Idle
            var Current:eta_phase = eta_phase.Busy
            Names:[eta_state]int = map{eta_phase.Idle => 0, eta_phase.Done => 2}
            ResetState():void = set Current = eta_kinds.eta_phase.Idle
            DoneNumber()<decides><transacts>:int = Names[eta_phase.Done]
        NextState(S:eta_state):eta_phase =
            case(S):
                eta_phase.Idle => eta_phase.Busy
                eta_phase.Busy => eta_kinds.eta_phase.Done
                eta_phase.Done => eta_state.Idle
        StartState():eta_kinds.eta_state = eta_kinds.eta_phase.Idle
        using{eta_kinds}
