// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "GenericPlatform/ICursor.h"
#include "Math/Vector2D.h"

class FWasmCursor : public ICursor
{
public:

	FWasmCursor();

	virtual ~FWasmCursor();

	virtual void* CreateCursorFromFile(const FString& InPathToCursorWithoutExtension, FVector2D HotSpot) override
	{
		return nullptr;
	}

	virtual void* CreateCursorFromRGBABuffer(const FColor* Pixels, int32 Width, int32 Height, FVector2D InHotSpot) override
	{
		return nullptr;
	}

	virtual FVector2D GetPosition() const override;

	virtual void SetPosition( const int32 X, const int32 Y ) override;

	virtual void SetType( const EMouseCursor::Type InNewCursor ) override;

	virtual EMouseCursor::Type GetType() const override
	{
		return CurrentType;
	}

	virtual void GetSize( int32& Width, int32& Height ) const override;

	virtual void Show( bool bShow ) override;

	virtual void Lock( const RECT* const Bounds ) override;

	virtual void SetTypeShape(EMouseCursor::Type InCursorType, void* CursorHandle) override { }

private:
	/** Sends the cursor's mode (hidden, the system cursor, or one Slate draws) to the browser main thread when it changes */
	void Apply();

	int32 AppliedMode = -1;
	EMouseCursor::Type CurrentType;
	FVector2D Position;	
	bool CursorStatus; 
	bool LockStatus; 

	friend class FWasmInputInterface;
};
