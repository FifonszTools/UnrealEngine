// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#include "UObject/Class.h"
#include "InputCoreTypes.h"
#include "Types/SlateEnums.h"
#include "GenericPlatform/GenericApplication.h"
#include "GenericPlatform/GenericPlatformInputDeviceMapper.h"
#include "Input/FocusCause.h"
#include "Input/VirtualPointerPosition.h"
#include "Layout/Geometry.h"
#include "Types/SlateVector2.h"
#include "Events.generated.h"

#define UE_API SLATECORE_API

class FWidgetPath;
class SWidget;
class SWindow;
enum class EGestureEvent : uint8;
enum class EGesturePhase : uint8;

/**
 * FFocusEvent is used when notifying widgets about keyboard focus changes
 * It is passed to event handlers dealing with keyboard focus
 */
USTRUCT(BlueprintType)
struct FFocusEvent
{
	GENERATED_USTRUCT_BODY()

public:

	/**
	 * UStruct Constructor.  Not meant for normal usage.
	 */
	UE_API FFocusEvent();

	/**
	 * Constructor.  Events are immutable once constructed.
	 *
	 * @param  InCause  The cause of the focus event
	 */
	FFocusEvent(const EFocusCause InCause, uint32 InUserIndex)
		: Cause(InCause)
		, UserIndex(InUserIndex)
	{ }

	/**
	 * Queries the reason for the focus change
	 *
	 * @return  The cause of the focus change
	 */
	EFocusCause GetCause() const
	{
		return Cause;
	}

	/**
	 * Queries the user that is changing focus
	 *
	 * @return  The user that is changing focus
	 */
	uint32 GetUser() const
	{
		return UserIndex;
	}

private:

	/** The cause of the focus change */
	EFocusCause Cause;

	/** User that is changing focus*/
	uint32 UserIndex;
};


USTRUCT(BlueprintType)
struct FCaptureLostEvent
{
	GENERATED_USTRUCT_BODY()

public:
	/**
	* UStruct Constructor.  Not meant for normal usage.
	*/
	FCaptureLostEvent()
		: UserIndex(0)
		, PointerIndex(0)
	{ }

	FCaptureLostEvent(int32 InUserIndex, int32 InPointerIndex)
		: UserIndex(InUserIndex)
		, PointerIndex(InPointerIndex)
	{ }

	/** User that is losing capture */
	int32 UserIndex;
	
	/** Pointer (Finger) that lost capture. */
	int32 PointerIndex;
};


/**
 * Base class for all mouse and keyevents.
 */
USTRUCT(BlueprintType)
struct FInputEvent
{
	GENERATED_USTRUCT_BODY()

public:

	/**
	 * UStruct Constructor.  Not meant for normal usage.
	 */
	FInputEvent()
		: ModifierKeys(FModifierKeysState())
		, bIsRepeat(false)
		, UserIndex(0)
		, InputDeviceId(INPUTDEVICEID_NONE)
		, EventPath(nullptr)
		, EventTimestamp(GetTimestampForNewEvent())
	{ }

	/**
	 * Constructor.  Events are immutable once constructed.
	 *
	 * @param  InModifierKeys  Modifier key state for this event
	 * @param  bInIsRepeat  True if this key is an auto-repeated keystroke
	 */
	FInputEvent(const FModifierKeysState& InModifierKeys, const int32 InUserIndex, const bool bInIsRepeat)
		: ModifierKeys(InModifierKeys)
		, bIsRepeat(bInIsRepeat)
		, UserIndex(InUserIndex)
		, InputDeviceId(FInputDeviceId::CreateFromInternalId(InUserIndex))
		, EventPath(nullptr)
		, EventTimestamp(GetTimestampForNewEvent())
	{ }

	FInputEvent(const FModifierKeysState& InModifierKeys, const FInputDeviceId InDeviceId, const bool bInIsRepeat)
		: ModifierKeys(InModifierKeys)
		, bIsRepeat(bInIsRepeat)
		, InputDeviceId(InDeviceId)
		, EventPath(nullptr)
		, EventTimestamp(GetTimestampForNewEvent())
	{
		// Set the User Index to the PlatformUser ID by default for backwards compatibility
		UserIndex = GetPlatformUserId().GetInternalId();
	}

	/**
	 * Constructor for events whose producer knows which platform user they were produced for (e.g.
	 * gamepad input dispatched with the user it was polled for). GetPlatformUserId returns
	 * InPlatformUserId directly instead of consulting the input device's live mapping, so routing
	 * stays with that user even if the device is remapped (e.g. disconnects) before the event
	 * finishes dispatching.
	 */
	FInputEvent(const FModifierKeysState& InModifierKeys, const FInputDeviceId InDeviceId, const FPlatformUserId InPlatformUserId, const bool bInIsRepeat)
		: ModifierKeys(InModifierKeys)
		, bIsRepeat(bInIsRepeat)
		, InputDeviceId(InDeviceId)
		, PlatformUserId(InPlatformUserId)
		, EventPath(nullptr)
		, EventTimestamp(GetTimestampForNewEvent())
	{
		// Set the User Index to the PlatformUser ID by default for backwards compatibility
		UserIndex = GetPlatformUserId().GetInternalId();
	}

	/**
	 * Virtual destructor.
	 */
	UE_API virtual ~FInputEvent();

public:

	/**
	 * Returns whether or not this character is an auto-repeated keystroke
	 *
	 * @return  True if this character is a repeat
	 */
	bool IsRepeat() const
	{
		return bIsRepeat;
	}

	/**
	 * Returns true if either shift key was down when this event occurred
	 *
	 * @return  True if shift is pressed
	 */
	bool IsShiftDown() const
	{
		return ModifierKeys.IsShiftDown();
	}

	/**
	 * Returns true if left shift key was down when this event occurred
	 */
	bool IsLeftShiftDown() const
	{
		return ModifierKeys.IsLeftShiftDown();
	}

	/**
	 * Returns true if right shift key was down when this event occurred
	 */
	bool IsRightShiftDown() const
	{
		return ModifierKeys.IsRightShiftDown();
	}

	/**
	 * Returns true if either control key was down when this event occurred
	 */
	bool IsControlDown() const
	{
		return ModifierKeys.IsControlDown();
	}

	/**
	 * Returns true if left control key was down when this event occurred
	 */
	bool IsLeftControlDown() const
	{
		return ModifierKeys.IsLeftControlDown();
	}

	/**
	 * Returns true if right control key was down when this event occurred
	 */
	bool IsRightControlDown() const
	{
		return ModifierKeys.IsRightControlDown();
	}

	/**
	 * Returns true if either alt key was down when this event occurred
	 */
	bool IsAltDown() const
	{
		return ModifierKeys.IsAltDown();
	}

	/**
	 * Returns true if left alt key was down when this event occurred
	 */
	bool IsLeftAltDown() const
	{
		return ModifierKeys.IsLeftAltDown();
	}

	/**
	 * Returns true if right alt key was down when this event occurred
	 */
	bool IsRightAltDown() const
	{
		return ModifierKeys.IsRightAltDown();
	}

	/**
	 * Returns true if either command key was down when this event occurred
	 */
	bool IsCommandDown() const
	{
		return ModifierKeys.IsCommandDown();
	}

	/**
	 * Returns true if left command key was down when this event occurred
	 */
	bool IsLeftCommandDown() const
	{
		return ModifierKeys.IsLeftCommandDown();
	}

	/**
	 * Returns true if right command key was down when this event occurred
	 */
	bool IsRightCommandDown() const
	{
		return ModifierKeys.IsRightCommandDown();
	}

	/**
	 * Returns true if caps lock was on when this event occurred
	 */
	bool AreCapsLocked() const
	{
		return ModifierKeys.AreCapsLocked();
	}

	/**
	 * Returns the complete set of modifier keys
	 */
	const FModifierKeysState& GetModifierKeys() const
	{
		return ModifierKeys;
	}

	/**
	* Returns the index of the user that generated this event.
	*/
	uint32 GetUserIndex() const
	{
		return UserIndex;
	}

	/**
	 * Returns the input device that caused this event.
	 */
	FInputDeviceId GetInputDeviceId() const
	{
		return InputDeviceId;
	}

	/**
	 * Returns the associated platform user that caused this event: the user the producer constructed
	 * the event with, when provided, otherwise the input device's current owner. The constructed
	 * user is authoritative for routing - the device's live mapping may already reflect a later
	 * state than this event (e.g. a disconnect remap processed while the event was in flight).
	 */
	UE_API FPlatformUserId GetPlatformUserId() const;

	/**
	 * @return The FPlatformTime::Cycles64() time the input happened; see EventTimestamp.
	 */
	uint64 GetEventTimestamp() const
	{
		return EventTimestamp;
	}

	/**
	 * @return The amount of time in milliseconds which have passed since the input happened
	 */
	double GetMillisecondsSinceEvent() const
	{
		return FPlatformTime::ToMilliseconds64(FPlatformTime::Cycles64() - EventTimestamp);
	}

	/** The event path provides additional context for handling */
	UE_API FGeometry FindGeometry(const TSharedRef<SWidget>& WidgetToFind) const;

	UE_API TSharedRef<SWindow> GetWindow() const;

	/** Set the widget path along which this event will be routed */
	void SetEventPath( const FWidgetPath& InEventPath )
	{
		EventPath = &InEventPath;
	}

	const FWidgetPath* GetEventPath() const
	{
		return EventPath;
	}

	UE_API virtual FText ToText() const;
	
	/** Is this event a pointer event (touch or cursor). */
	UE_API virtual bool IsPointerEvent() const;

	/** Is this event a key event. */
	UE_API virtual bool IsKeyEvent() const;

protected:

	// State of modifier keys when this event happened.
	FModifierKeysState ModifierKeys;

	// True if this key was auto-repeated.
	bool bIsRepeat;

	// The index of the user that caused the event.
	uint32 UserIndex;
	
	// The ID of the input device that caused this event.
	FInputDeviceId InputDeviceId;

	// The platform user this event was produced for; PLATFORMUSERID_NONE when the producer did not
	// provide one (GetPlatformUserId then falls back to the input device's live mapping).
	FPlatformUserId PlatformUserId = PLATFORMUSERID_NONE;

	// Events are sent along paths. See (GetEventPath).
	const FWidgetPath* EventPath;

	// When the input happened, on the FPlatformTime::Cycles64() clock: the OS event time when the platform provided
	// one (see FInputEventTimestampScope), otherwise the time of construction.
	uint64 EventTimestamp;

private:
	static SLATECORE_API uint64 GetTimestampForNewEvent();
};

template<>
struct TStructOpsTypeTraits<FInputEvent> : public TStructOpsTypeTraitsBase2<FInputEvent>
{
	enum
	{
		WithCopy = true,
	};
};

/**
 * FKeyEvent describes a key action (keyboard/controller key/button pressed or released.)
 * It is passed to event handlers dealing with key input.
 */
USTRUCT(BlueprintType)
struct FKeyEvent : public FInputEvent
{
	GENERATED_USTRUCT_BODY()

public:
	/**
	 * UStruct Constructor.  Not meant for normal usage.
	 */
	UE_API FKeyEvent();

	/**
	 * Constructor.  Events are immutable once constructed.
	 *
	 * @param  InKey  The key that this event is for
	 * @param  InModifierKeys  Modifier key state for this event
	 * @param  bInIsRepeat  True if this key is an auto-repeated keystroke
	 */
	UE_API FKeyEvent(const FKey InKey,
		const FModifierKeysState& InModifierKeys,
		const uint32 InUserIndex,
		const bool bInIsRepeat,
		const uint32 InCharacterCode,
		const uint32 InKeyCode
	);
	
	UE_API FKeyEvent(const FKey InKey,
		const FModifierKeysState& InModifierKeys,
		const FInputDeviceId InDeviceId,
		const bool bInIsRepeat,
		const uint32 InCharacterCode,
		const uint32 InKeyCode,
		const TOptional<int32> InOptionalSlateUserIndex = TOptional<int32>()
	);

	/** Constructor for producers that know which platform user the key event was produced for - see FInputEvent::GetPlatformUserId. */
	UE_API FKeyEvent(const FKey InKey,
		const FModifierKeysState& InModifierKeys,
		const FInputDeviceId InDeviceId,
		const FPlatformUserId InPlatformUserId,
		const bool bInIsRepeat,
		const uint32 InCharacterCode,
		const uint32 InKeyCode,
		const TOptional<int32> InOptionalSlateUserIndex = TOptional<int32>()
	);

	UE_API virtual ~FKeyEvent();

	/**
	 * Returns the name of the key for this event
	 *
	 * @return  Key name
	 */
	FKey GetKey() const
	{
		return Key;
	}

	/**
	 * Returns the character code for this event.
	 *
	 * @return  Character code or 0 if this event was not a character key press
	 */
	uint32 GetCharacter() const
	{
		return CharacterCode;
	}

	/**
	 * Returns the key code received from hardware before any conversion/mapping.
	 *
	 * @return  Key code received from hardware
	 */
	uint32 GetKeyCode() const
	{
		return KeyCode;
	}

	UE_API virtual FText ToText() const override;

	UE_API virtual bool IsKeyEvent() const override;

private:
	// Name of the key that was pressed.
	FKey Key;

	// The character code of the key that was pressed.  Only applicable to typed character keys, 0 otherwise.
	uint32 CharacterCode;

	// Original key code received from hardware before any conversion/mapping
	uint32 KeyCode;
};

template<>
struct TStructOpsTypeTraits<FKeyEvent> : public TStructOpsTypeTraitsBase2<FKeyEvent>
{
	enum
	{
		WithCopy = true,
	};
};


/**
 * FAnalogEvent describes a analog key value.
 * It is passed to event handlers dealing with analog keys.
 */
USTRUCT(BlueprintType)
struct FAnalogInputEvent
	: public FKeyEvent
{
	GENERATED_USTRUCT_BODY()

public:
	/**
	* UStruct Constructor.  Not meant for normal usage.
	*/
	FAnalogInputEvent()
		: FKeyEvent(FKey(), FModifierKeysState(), false, 0, 0, 0)
		, AnalogValue(0.0f)
	{
	}

	/**
	 * Constructor.  Events are immutable once constructed.
	 *
	 * @param  InKey  The key that this event is for
	 * @param  InModifierKeys  Modifier key state for this event
	 * @param  bInIsRepeat  True if this key is an auto-repeated keystroke
	 */
	FAnalogInputEvent(const FKey InKey,
		const FModifierKeysState& InModifierKeys,
		const uint32 InUserIndex,
		const bool bInIsRepeat,
		const uint32 InCharacterCode,
		const uint32 InKeyCode,
		const float InAnalogValue
		)
		: FKeyEvent(InKey, InModifierKeys, InUserIndex, bInIsRepeat, InCharacterCode, InKeyCode)
		, AnalogValue(InAnalogValue)
	{ }

	FAnalogInputEvent(const FKey InKey,
		const FModifierKeysState& InModifierKeys,
		const FInputDeviceId InDeviceId,
		const bool bInIsRepeat,
		const uint32 InCharacterCode,
		const uint32 InKeyCode,
		const float InAnalogValue,
		const TOptional<int32> InOptionalSlateUserIndex = TOptional<int32>()
	)
		: FKeyEvent(InKey, InModifierKeys, InDeviceId, bInIsRepeat, InCharacterCode, InKeyCode, InOptionalSlateUserIndex)
		, AnalogValue(InAnalogValue)
	{ }

	/** Constructor for producers that know which platform user the analog event was produced for - see FInputEvent::GetPlatformUserId. */
	FAnalogInputEvent(const FKey InKey,
		const FModifierKeysState& InModifierKeys,
		const FInputDeviceId InDeviceId,
		const FPlatformUserId InPlatformUserId,
		const bool bInIsRepeat,
		const uint32 InCharacterCode,
		const uint32 InKeyCode,
		const float InAnalogValue,
		const TOptional<int32> InOptionalSlateUserIndex = TOptional<int32>()
	)
		: FKeyEvent(InKey, InModifierKeys, InDeviceId, InPlatformUserId, bInIsRepeat, InCharacterCode, InKeyCode, InOptionalSlateUserIndex)
		, AnalogValue(InAnalogValue)
	{ }

	UE_API virtual ~FAnalogInputEvent();

	/**
	 * Returns the analog value between 0 and 1.
	 * 0 being not pressed at all, 1 being fully pressed.
	 * Non analog keys will only be 0 or 1.
	 *
	 * @return Analog value between 0 and 1.  1 being fully pressed, 0 being not pressed at all
	 */
	float GetAnalogValue() const { return AnalogValue; }

	UE_API virtual FText ToText() const override;

private:
	//  Analog value between 0 and 1 (0 being not pressed at all, 1 being fully pressed).
	float AnalogValue;
};

template<>
struct TStructOpsTypeTraits<FAnalogInputEvent> : public TStructOpsTypeTraitsBase2<FAnalogInputEvent>
{
	enum
	{
		WithCopy = true,
	};
};

/**
 * FCharacterEvent describes a keyboard action where the utf-16 code is given.  Used for OnKeyChar messages
 */
USTRUCT(BlueprintType)
struct FCharacterEvent
	: public FInputEvent
{
	GENERATED_USTRUCT_BODY()

public:
	/**
	 * UStruct Constructor.  Not meant for normal usage.
	 */
	FCharacterEvent()
		: FInputEvent(FModifierKeysState(), 0, false)
		, Character(0)
	{
	}

	FCharacterEvent(const TCHAR InCharacter, const FModifierKeysState& InModifierKeys, const uint32 InUserIndex, const bool bInIsRepeat)
		: FInputEvent(InModifierKeys, InUserIndex, bInIsRepeat)
		, Character(InCharacter)
	{ }

	FCharacterEvent(const TCHAR InCharacter, const FModifierKeysState& InModifierKeys, const FInputDeviceId InDeviceId, const bool bInIsRepeat)
		: FInputEvent(InModifierKeys, InDeviceId, bInIsRepeat)
		, Character(InCharacter)
	{ }

	UE_API virtual ~FCharacterEvent();

	/**
	 * Returns the character for this event
	 *
	 * @return  Character
	 */
	TCHAR GetCharacter() const
	{
		return Character;
	}

	UE_API virtual FText ToText() const override;	

private:

	// The character that was pressed.
	TCHAR Character;
};


template<>
struct TStructOpsTypeTraits<FCharacterEvent> : public TStructOpsTypeTraitsBase2<FCharacterEvent>
{
	enum
	{
		WithCopy = true,
	};
};

/**
 * Helper class to auto-populate a set with the set of "keys" a touch represents
 */
class FTouchKeySet
	: public TSet<FKey>
{
public:

	/**
	 * Creates and initializes a new instance with the specified key.
	 *
	 * @param Key The key to insert into the set.
	 */
	FTouchKeySet(FKey Key)
	{
		this->Add(Key);
	}

public:

	// The standard set consists of just the left mouse button key.
	UE_API static const FTouchKeySet StandardSet;

	// The empty set contains no valid keys.
	UE_API static const FTouchKeySet EmptySet;
};



/**
 * FPointerEvent describes a mouse or touch action (e.g. Press, Release, Move, etc).
 * It is passed to event handlers dealing with pointer-based input.
 */
USTRUCT(BlueprintType)
struct FPointerEvent
	: public FInputEvent
{
	GENERATED_USTRUCT_BODY()
public:

	/**
	 * UStruct Constructor.  Not meant for normal usage.
	 */
	UE_API FPointerEvent();

	/** Events are immutable once constructed. */
	UE_API FPointerEvent(
		uint32 InPointerIndex,
		const FVector2f& InScreenSpacePosition,
		const FVector2f& InLastScreenSpacePosition,
		const TSet<FKey>& InPressedButtons,
		FKey InEffectingButton,
		float InWheelDelta,
		const FModifierKeysState& InModifierKeys
	);

	UE_API FPointerEvent(
		uint32 InUserIndex,
		uint32 InPointerIndex,
		const FVector2f& InScreenSpacePosition,
		const FVector2f& InLastScreenSpacePosition,
		const TSet<FKey>& InPressedButtons,
		FKey InEffectingButton,
		float InWheelDelta,
		const FModifierKeysState& InModifierKeys
	);

	UE_API FPointerEvent(
		FInputDeviceId InDeviceId,
		uint32 InPointerIndex,
		const FVector2f& InScreenSpacePosition,
		const FVector2f& InLastScreenSpacePosition,
		const TSet<FKey>& InPressedButtons,
		FKey InEffectingButton,
		float InWheelDelta,
		const FModifierKeysState& InModifierKeys,
		const TOptional<int32> InOptionalSlateUserIndex = TOptional<int32>()
	);

	UE_API FPointerEvent(
		uint32 InUserIndex,
		uint32 InPointerIndex,
		const FVector2f& InScreenSpacePosition,
		const FVector2f& InLastScreenSpacePosition,
		const FVector2f& InDelta,
		const TSet<FKey>& InPressedButtons,
		const FModifierKeysState& InModifierKeys
	);

	/** A constructor for raw mouse events */
	UE_API FPointerEvent(
		uint32 InPointerIndex,
		const FVector2f& InScreenSpacePosition,
		const FVector2f& InLastScreenSpacePosition,
		const FVector2f& InDelta,
		const TSet<FKey>& InPressedButtons,
		const FModifierKeysState& InModifierKeys
	);

	UE_API FPointerEvent(
		const uint32 InUserIndex,
		const uint32 InPointerIndex,
		const FVector2f& InScreenSpacePosition,
		const FVector2f& InLastScreenSpacePosition,
		const float InForce,
		const bool bPressLeftMouseButton,
		const bool bInIsForceChanged = false,
		const bool bInIsFirstMove = false,
		const FModifierKeysState& InModifierKeys = FModifierKeysState()
	);

	UE_API FPointerEvent(
		const FInputDeviceId InDeviceId,
		const uint32 InPointerIndex,
		const FVector2f& InScreenSpacePosition,
		const FVector2f& InLastScreenSpacePosition,
		const float InForce,
		const bool bPressLeftMouseButton,
		const bool bInIsForceChanged = false,
		const bool bInIsFirstMove = false,
		const FModifierKeysState& InModifierKeys = FModifierKeysState(),
		const TOptional<int32> InOptionalSlateUserIndex = TOptional<int32>()
	);

	/** A constructor for gesture events */
	UE_API FPointerEvent(
		const FVector2f& InScreenSpacePosition,
		const FVector2f& InLastScreenSpacePosition,
		const TSet<FKey>& InPressedButtons,
		const FModifierKeysState& InModifierKeys,
		EGestureEvent InGestureType,
		EGesturePhase InGesturePhase,
		const FVector2f& InGestureDelta,
		bool bInIsDirectionInvertedFromDevice
	);

	/** A constructor for gesture events with a specific input device */
	UE_API FPointerEvent(
		FInputDeviceId InDeviceId,
		const FVector2f& InScreenSpacePosition,
		const FVector2f& InLastScreenSpacePosition,
		const TSet<FKey>& InPressedButtons,
		const FModifierKeysState& InModifierKeys,
		EGestureEvent InGestureType,
		EGesturePhase InGesturePhase,
		const FVector2f& InGestureDelta,
		bool bInIsDirectionInvertedFromDevice,
		const TOptional<int32> InOptionalSlateUserIndex = TOptional<int32>()
	);

	/** A constructor to alter cursor positions */
	FPointerEvent(
		const FPointerEvent& Other,
		const FVector2f& InScreenSpacePosition,
		const FVector2f& InLastScreenSpacePosition)
	{
		*this = Other;
		ScreenSpacePosition = InScreenSpacePosition;
		LastScreenSpacePosition = InLastScreenSpacePosition;
	}

	UE_API virtual ~FPointerEvent();

public:

	/** Returns The position of the cursor in screen space */
	const FVector2f& GetScreenSpacePosition() const { return ScreenSpacePosition; }

	/** Returns the position of the cursor in screen space last time we handled an input event */
	const FVector2f& GetLastScreenSpacePosition() const { return LastScreenSpacePosition; }

	/** Returns the distance the mouse traveled since the last event was handled. */
	const FVector2f& GetCursorDelta() const { return CursorDelta; }

	/** Mouse buttons that are currently pressed */
	bool IsMouseButtonDown( FKey MouseButton ) const { return PressedButtons.Contains( MouseButton ); }

	/** Mouse button that caused this event to be raised (possibly FKey::Invalid) */
	FKey GetEffectingButton() const { return EffectingButton; }
	
	/** How much did the mouse wheel turn since the last mouse event */
	float GetWheelDelta() const { return UE_REAL_TO_FLOAT(WheelOrGestureDelta.Y); }

	/** Returns the unique identifier of the pointer (e.g., finger index) */
	uint32 GetPointerIndex() const { return PointerIndex; }

	/** Returns the force of a touch (1.0f is mapped to an general touch force, < 1 is "light", > 1 is "heavy", and 10 is the max force possible) */
	float GetTouchForce() const { return Force; }

	/** Is this event a result from a touch (as opposed to a mouse) */
	bool IsTouchEvent() const { return bIsTouchEvent; }

	/** Is this event a special force-change touch event */
	bool IsTouchForceChangedEvent() const { return bIsTouchForceChanged; }

	/** Is this event a special first-move touch event */
	bool IsTouchFirstMoveEvent() const { return bIsTouchFirstMove; }

	/** Returns the type of touch gesture */
	EGestureEvent GetGestureType() const { return GestureType; }

	/** Returns the phase of the gesture (Started, Update, Ended) */
	EGesturePhase GetGesturePhase() const { return GesturePhase; }

	/** Returns the change in gesture value since the last gesture event of the same type. */
	const FVector2f& GetGestureDelta() const { return WheelOrGestureDelta; }

	/** Is the gesture delta inverted */
	bool IsDirectionInvertedFromDevice() const { return bIsDirectionInvertedFromDevice; }

	/** Returns the full set of pressed buttons */
	const TSet<FKey>& GetPressedButtons() const { return PressedButtons; }

	UE_API virtual FText ToText() const override;

	UE_API virtual bool IsPointerEvent() const override;

	template<typename PointerEventType>
	static PointerEventType MakeTranslatedEvent( const PointerEventType& InPointerEvent, const FVirtualPointerPosition& VirtualPosition )
	{
		PointerEventType NewEvent = InPointerEvent;
		NewEvent.ScreenSpacePosition = VirtualPosition.CurrentCursorPosition;
		NewEvent.LastScreenSpacePosition = VirtualPosition.LastCursorPosition;
		//NewEvent.CursorDelta = VirtualPosition.GetDelta();
		return NewEvent;
	}

private:

	FVector2f ScreenSpacePosition;
	FVector2f LastScreenSpacePosition;
	FVector2f CursorDelta;
	TSet<FKey> PressedButtons;
	FKey EffectingButton;
	uint32 PointerIndex;
	float Force;
	bool bIsTouchEvent;
	EGestureEvent GestureType;
	EGesturePhase GesturePhase;
	FVector2f WheelOrGestureDelta;
	bool bIsDirectionInvertedFromDevice;
	bool bIsTouchForceChanged;
	bool bIsTouchFirstMove;
	// NOTE: This struct relies on the compiler-generated copy/assignment; new members must be copyable.
};


template<>
struct TStructOpsTypeTraits<FPointerEvent> : public TStructOpsTypeTraitsBase2<FPointerEvent>
{
	enum
	{
		WithCopy = true,
	};
};


/**
 * FMotionEvent describes a touch pad action (press, move, lift)
 * It is passed to event handlers dealing with touch input.
 */
USTRUCT(BlueprintType)
struct FMotionEvent
	: public FInputEvent
{
	GENERATED_USTRUCT_BODY()

public:
	/**
	* UStruct Constructor.  Not meant for normal usage.
	*/
	FMotionEvent()
		: Tilt(FVector(0, 0, 0))
		, RotationRate(FVector(0, 0, 0))
		, Gravity(FVector(0, 0, 0))
		, Acceleration(FVector(0, 0, 0))
	{ }

	FMotionEvent(
		uint32 InUserIndex,
		const FVector& InTilt, 
		const FVector& InRotationRate, 
		const FVector& InGravity, 
		const FVector& InAcceleration
	)
		: FInputEvent(FModifierKeysState(), InUserIndex, false)
		, Tilt(InTilt)
		, RotationRate(InRotationRate)
		, Gravity(InGravity)
		, Acceleration(InAcceleration)
	{ }

	FMotionEvent(
		const FInputDeviceId InDeviceId,
		const FVector& InTilt,
		const FVector& InRotationRate,
		const FVector& InGravity,
		const FVector& InAcceleration,
		const TOptional<int32> InOptionalSlateUserIndex = TOptional<int32>()
	)
		: FInputEvent(FModifierKeysState(), InDeviceId, false)
		, Tilt(InTilt)
		, RotationRate(InRotationRate)
		, Gravity(InGravity)
		, Acceleration(InAcceleration)
	{
		if (InOptionalSlateUserIndex.IsSet())
		{
			UserIndex = InOptionalSlateUserIndex.GetValue();
		}
	}

public:

	/** Returns the current tilt of the device/controller */
	const FVector& GetTilt() const { return Tilt; }

	/** Returns otation speed */
	const FVector& GetRotationRate() const { return RotationRate; }

	/** Returns the gravity vector (pointing down into the ground) */
	const FVector& GetGravity() const { return Gravity; }

	/** Returns the 3D acceleration of the device */
	const FVector& GetAcceleration() const { return Acceleration; }

private:

	// The current tilt of the device/controller.
	FVector Tilt;

	// The rotation speed.
	FVector RotationRate;

	// The gravity vector (pointing down into the ground).
	FVector Gravity;

	// The 3D acceleration of the device.
	FVector Acceleration;
};


template<>
struct TStructOpsTypeTraits<FMotionEvent> : public TStructOpsTypeTraitsBase2<FMotionEvent>
{
	enum
	{
		WithCopy = true,
	};
};

/**
* FNavigationEvent describes a navigation action (Left, Right, Up, Down)
* It is passed to event handlers dealing with navigation.
*/
USTRUCT(BlueprintType)
struct FNavigationEvent
	: public FInputEvent
{
	GENERATED_USTRUCT_BODY()

public:
	/**
	* UStruct Constructor.  Not meant for normal usage.
	*/
	FNavigationEvent()
		: NavigationType(EUINavigation::Invalid)
		, NavigationGenesis(ENavigationGenesis::User)
	{ }

	FNavigationEvent(const FModifierKeysState& InModifierKeys, const int32 InUserIndex, EUINavigation InNavigationType, ENavigationGenesis InNavigationGenesis)
		: FInputEvent(InModifierKeys, InUserIndex, false)
		, NavigationType(InNavigationType)
		, NavigationGenesis(InNavigationGenesis)
	{ }

	FNavigationEvent(const FModifierKeysState& InModifierKeys, const FInputDeviceId InDeviceId, EUINavigation InNavigationType, ENavigationGenesis InNavigationGenesis)
		: FInputEvent(InModifierKeys, InDeviceId, false)
		, NavigationType(InNavigationType)
		, NavigationGenesis(InNavigationGenesis)
	{ }

public:

	/** Returns the type of navigation request (Left, Right, Up, Down) */
	EUINavigation GetNavigationType() const { return NavigationType; }

	/** Returns the genesis of the navigation request (Keyboard, Controller, User) */
	ENavigationGenesis GetNavigationGenesis() const { return NavigationGenesis; }

private:

	// The navigation type
	EUINavigation NavigationType;

	// The navigation genesis
	ENavigationGenesis NavigationGenesis;
};


template<>
struct TStructOpsTypeTraits<FNavigationEvent> : public TStructOpsTypeTraitsBase2<FNavigationEvent>
{
	enum
	{
		WithCopy = true,
	};
};

/**
 * FWindowActivateEvent describes a window being activated or deactivated.
 * (i.e. brought to the foreground or moved to the background)
 * This event is only passed to top level windows; most widgets are incapable
 * of receiving this event.
 */
class FWindowActivateEvent
{
public:

	enum EActivationType
	{
		EA_Activate,
		EA_ActivateByMouse,
		EA_Deactivate
	};

	FWindowActivateEvent( EActivationType InActivationType, TSharedRef<SWindow> InAffectedWindow )
		: ActivationType(InActivationType)
		, AffectedWindow(InAffectedWindow)
	{ }

public:

	/** Describes what actually happened to the window (e.g. Activated, Deactivated, Activated by a mouse click) */
	EActivationType GetActivationType() const
	{
		return ActivationType;
	}

	/** Sets what actually happened to the window (e.g. Activated, Deactivated, Activated by a mouse click) */
	void SetActivationType(EActivationType InActivationType)
	{
		ActivationType = InActivationType;
	}

	/** The window that this activation/deactivation happened to */
	TSharedRef<SWindow> GetAffectedWindow() const
	{
		return AffectedWindow;
	}

private:

	EActivationType ActivationType;
	TSharedRef<SWindow> AffectedWindow;
};

#undef UE_API
