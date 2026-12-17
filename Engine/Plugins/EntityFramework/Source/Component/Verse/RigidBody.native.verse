# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using { /Verse.org/Native }
using { /Verse.org/SpatialMath }

#@experimental
rigid_body<native><epic_internal> := class<final>:

    #
    # Properties
    #

    var Mass<public><getter(GetMassInKg)><setter(SetMassInKg)>:float = external{}
    var Inertia<public><getter(GetInertia)><setter(SetInertia)>:vector3 = external{}
    var LocalMassTranslation<public><getter(GetLocalMassTranslation)><setter(SetLocalMassTranslation)>:vector3 = external{}
    var LocalMassRotation<public><getter(GetLocalMassRotation)><setter(SetLocalMassRotation)>:rotation = external{}
    var GlobalMassTranslation<public><getter(GetGlobalMassTranslation)><setter(SetGlobalMassTranslation)>:vector3 = external{}
    var GlobalTranslation<public><getter(GetGlobalTranslation)><setter(SetGlobalTranslation)>:vector3 = external{}
    var GlobalRotation<public><getter(GetGlobalRotation)><setter(SetGlobalRotation)>:rotation = external{}
    #var LinearDamping<public><getter(GetLinearDamping)><setter(SetLinearDamping)>:float = external{}
    #var AngularDamping<public><getter(GetAngularDamping)><setter(SetAngularDamping)>:float = external{}
    var LinearVelocity<public><getter(GetLinearVelocity)><setter(SetLinearVelocity)>:vector3 = external{}
    var AngularVelocity<public><getter(GetAngularVelocity)><setter(SetAngularVelocity)>:vector3 = external{}
    var IsDynamic<public><getter(GetIsDynamic)><setter(SetIsDynamic)>:logic = external{}

    #
    # Functions
    #

    AddLinearImpulse<public><native>(LinearImpulseVector:vector3)<transacts>:void;
    AddAngularImpulse<public><native>(AngularImpulseVector:vector3)<transacts>:void;

    #
    # Accessors
    #

    # Mass
    GetMassInKg<private><native>(:accessor)<transacts>:float
    SetMassInKg<private><native>(:accessor, :float)<transacts>:void

    # Inertia
    GetInertia<private><native>(:accessor)<transacts>:vector3
    SetInertia<private><native>(:accessor, :vector3)<transacts>:void
    GetInertia<private>(Accessor:accessor, MemberName:[]char)<transacts>:float =
        case(MemberName):
            "Forward" => GetInertia(Accessor).Forward
            "Left" => GetInertia(Accessor).Left
            "Up" => GetInertia(Accessor).Up
            _ => Err("Unknown member name")
    SetInertia<private>(Accessor:accessor, MemberName:[]char, Value:float)<transacts>:void =
        var Vector:vector3 = GetInertia(Accessor)
        case(MemberName):
            "Forward" => set Vector.Forward = Value
            "Left" => set Vector.Left = Value
            "Up" => set Vector.Up = Value
            _ => Err("Unknown member name")
        SetInertia(Accessor, Vector)

    # LocalMassTranslation
    GetLocalMassTranslation<private><native>(:accessor)<transacts>:vector3
    SetLocalMassTranslation<private><native>(:accessor, :vector3)<transacts>:void
    GetLocalMassTranslation<private>(Accessor:accessor, MemberName:[]char)<transacts>:float =
        case(MemberName):
            "Forward" => GetLocalMassTranslation(Accessor).Forward
            "Left" => GetLocalMassTranslation(Accessor).Left
            "Up" => GetLocalMassTranslation(Accessor).Up
            _ => Err("Unknown member name")
    SetLocalMassTranslation<private>(Accessor:accessor, MemberName:[]char, Value:float)<transacts>:void =
        var Vector:vector3 = GetLocalMassTranslation(Accessor)
        case(MemberName):
            "Forward" => set Vector.Forward = Value
            "Left" => set Vector.Left = Value
            "Up" => set Vector.Up = Value
            _ => Err("Unknown member name")
        SetLocalMassTranslation(Accessor, Vector)

    # LocalMassRotation
    GetLocalMassRotation<private><native>(:accessor)<transacts>:rotation
    SetLocalMassRotation<private><native>(:accessor, :rotation)<transacts>:void

    # GlobalMassTranslation
    GetGlobalMassTranslation<private><native>(:accessor)<transacts>:vector3
    SetGlobalMassTranslation<private><native>(:accessor, :vector3)<transacts>:void
    GetGlobalMassTranslation<private>(Accessor:accessor, MemberName:[]char)<transacts>:float =
        case(MemberName):
            "Forward" => GetGlobalMassTranslation(Accessor).Forward
            "Left" => GetGlobalMassTranslation(Accessor).Left
            "Up" => GetGlobalMassTranslation(Accessor).Up
            _ => Err("Unknown member name")
    SetGlobalMassTranslation<private>(Accessor:accessor, MemberName:[]char, Value:float)<transacts>:void =
        var Vector:vector3 = GetGlobalMassTranslation(Accessor)
        case(MemberName):
            "Forward" => set Vector.Forward = Value
            "Left" => set Vector.Left = Value
            "Up" => set Vector.Up = Value
            _ => Err("Unknown member name")
        SetGlobalMassTranslation(Accessor, Vector)

    # GlobalRotation
    GetGlobalRotation<private><native>(:accessor)<transacts>:rotation
    SetGlobalRotation<private><native>(:accessor, :rotation)<transacts>:void

    # GlobalTranslation
    GetGlobalTranslation<private><native>(:accessor)<transacts>:vector3
    SetGlobalTranslation<private><native>(:accessor, :vector3)<transacts>:void
    GetGlobalTranslation<private>(Accessor:accessor, MemberName:[]char)<transacts>:float =
        case(MemberName):
            "Forward" => GetGlobalTranslation(Accessor).Forward
            "Left" => GetGlobalTranslation(Accessor).Left
            "Up" => GetGlobalTranslation(Accessor).Up
            _ => Err("Unknown member name")
    SetGlobalTranslation<private>(Accessor:accessor, MemberName:[]char, Value:float)<transacts>:void =
        var Vector:vector3 = GetGlobalTranslation(Accessor)
        case(MemberName):
            "Forward" => set Vector.Forward = Value
            "Left" => set Vector.Left = Value
            "Up" => set Vector.Up = Value
            _ => Err("Unknown member name")
        SetGlobalTranslation(Accessor, Vector)

    # LinearVelocity
    GetLinearVelocity<private><native>(:accessor)<transacts>:vector3
    SetLinearVelocity<private><native>(:accessor, :vector3)<transacts>:void
    GetLinearVelocity<private>(Accessor:accessor, MemberName:[]char)<transacts>:float =
        case(MemberName):
            "Forward" => GetLinearVelocity(Accessor).Forward
            "Left" => GetLinearVelocity(Accessor).Left
            "Up" => GetLinearVelocity(Accessor).Up
            _ => Err("Unknown member name")
    SetLinearVelocity<private>(Accessor:accessor, MemberName:[]char, Value:float)<transacts>:void =
        var Vector:vector3 = GetLinearVelocity(Accessor)
        case(MemberName):
            "Forward" => set Vector.Forward = Value
            "Left" => set Vector.Left = Value
            "Up" => set Vector.Up = Value
            _ => Err("Unknown member name")
        SetLinearVelocity(Accessor, Vector)

    # AngularVelocity
    GetAngularVelocity<private><native>(:accessor)<transacts>:vector3
    SetAngularVelocity<private><native>(:accessor, :vector3)<transacts>:void
    GetAngularVelocity<private>(Accessor:accessor, MemberName:[]char)<transacts>:float =
        case(MemberName):
            "Forward" => GetAngularVelocity(Accessor).Forward
            "Left" => GetAngularVelocity(Accessor).Left
            "Up" => GetAngularVelocity(Accessor).Up
            _ => Err("Unknown member name")
    SetAngularVelocity<private>(Accessor:accessor, MemberName:[]char, Value:float)<transacts>:void =
        var Vector:vector3 = GetAngularVelocity(Accessor)
        case(MemberName):
            "Forward" => set Vector.Forward = Value
            "Left" => set Vector.Left = Value
            "Up" => set Vector.Up = Value
            _ => Err("Unknown member name")
        SetAngularVelocity(Accessor, Vector)

    GetIsDynamic<private><native>(:accessor)<transacts>:logic
    SetIsDynamic<private><native>(:accessor, :logic)<transacts>:void
