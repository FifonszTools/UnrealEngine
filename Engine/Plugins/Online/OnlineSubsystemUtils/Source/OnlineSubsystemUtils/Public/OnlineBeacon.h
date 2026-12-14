// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Engine/NetworkDelegates.h"
#include "GameFramework/Actor.h"
#include "Engine/NetDriver.h"
#include "OnlineBeacon.generated.h"

namespace EEndPlayReason { enum Type : int; }
namespace ENetworkFailure { enum Type : int; }

class FInBunch;
class UChannel;
class UNetConnection;

ONLINESUBSYSTEMUTILS_API DECLARE_LOG_CATEGORY_EXTERN(LogBeacon, Log, All);

/** States that a beacon can be in */
namespace EBeaconState
{
	enum Type
	{
		AllowRequests,
		DenyRequests
	};
}

enum class EBeaconFailureReason : uint8
{
	Unknown = 0,
	TransportError = 1,   
	VersionMismatch = 2,
	InitFailure = 3,
	EncryptionFailure = 4,
	ApplicationError = 5,
	TimeOut
};

inline const TCHAR* LexToString(EBeaconFailureReason Value)
{
	switch (Value)
	{
	case EBeaconFailureReason::Unknown:
		return TEXT("Unknown");
	case EBeaconFailureReason::TransportError:
		return TEXT("TransportError");
	case EBeaconFailureReason::VersionMismatch:
		return TEXT("VersionMismatch");
	case EBeaconFailureReason::InitFailure:
		return TEXT("FailedToInitBeacon");
	case EBeaconFailureReason::EncryptionFailure:
		return TEXT("EncryptionFailure");
	case EBeaconFailureReason::ApplicationError:
		return TEXT("ApplicationError");
	case EBeaconFailureReason::TimeOut:
		return TEXT("TimeOut");
	default:
		return TEXT("Unknown");
	}
}

/**
 * Base class for beacon communication (Unreal Networking, but outside normal gameplay traffic)
 */
UCLASS(MinimalApi, transient, config=Engine, notplaceable)
class AOnlineBeacon : public AActor, public FNetworkNotify
{
	GENERATED_UCLASS_BODY()

	//~ Begin AActor Interface
	ONLINESUBSYSTEMUTILS_API virtual void OnActorChannelOpen(FInBunch& InBunch, UNetConnection* Connection) override;
	ONLINESUBSYSTEMUTILS_API virtual bool IsRelevancyOwnerFor(const AActor* ReplicatedActor, const AActor* ActorOwner, const AActor* ConnectionActor) const override;
	ONLINESUBSYSTEMUTILS_API virtual bool IsNetRelevantFor(const AActor* RealViewer, const AActor* ViewTarget, const FVector& SrcLocation) const override;
	virtual const AActor* GetNetOwner() const override { return nullptr; }
	virtual UNetConnection* GetNetConnection() const override { return nullptr; }
	virtual bool IsLevelBoundsRelevant() const override { return false; }
	ONLINESUBSYSTEMUTILS_API virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	//~ End AActor Interface

	//~ Begin FNetworkNotify Interface
	ONLINESUBSYSTEMUTILS_API virtual EAcceptConnection::Type NotifyAcceptingConnection() override;
	ONLINESUBSYSTEMUTILS_API virtual void NotifyAcceptedConnection(UNetConnection* Connection) override;
	ONLINESUBSYSTEMUTILS_API virtual bool NotifyAcceptingChannel(UChannel* Channel) override;
	ONLINESUBSYSTEMUTILS_API virtual void NotifyControlMessage(UNetConnection* Connection, uint8 MessageType, FInBunch& Bunch) override;
	//~ End FNetworkNotify Interface
	
    /**
	 * Get the current state of the beacon
	 *
	 * @return state of the beacon
	 */
	EBeaconState::Type GetBeaconState() const { return BeaconState; }

	/**
	 * Notification of network error messages, allows a beacon to handle the failure
	 *
	 * @param	World associated with failure
	 * @param	NetDriver associated with failure
	 * @param	FailureType	the type of error
	 * @param	ErrorString	additional string detailing the error
	 */
	ONLINESUBSYSTEMUTILS_API virtual void HandleNetworkFailure(UWorld* World, UNetDriver *NetDriver, ENetworkFailure::Type FailureType, const FString& ErrorString);

	/**
	 * Set Beacon state 
	 *
	 * @bPause should the beacon stop accepting requests
	 */
	ONLINESUBSYSTEMUTILS_API void PauseBeaconRequests(bool bPause);

	/** Beacon cleanup and net driver destruction */
	ONLINESUBSYSTEMUTILS_API virtual void DestroyBeacon();

	/** Reason and message of the most recent OnFailure(Reason, Message), for FOnHostConnectionFailure listeners that receive no arguments. */
	EBeaconFailureReason GetLastFailureReason() const { return LastFailureReason; }
	const FString& GetLastFailureMessage() const { return LastFailureMessage; }

protected:

	ONLINESUBSYSTEMUTILS_API void CleanupNetDriver();

	/** Time beacon will wait to establish a connection with the beacon host */
	UPROPERTY(Config)
	float BeaconConnectionInitialTimeout;
	/** Time beacon will wait for packets after establishing a connection before giving up */
	UPROPERTY(Config)
	float BeaconConnectionTimeout;
	/** If greater than 0, overrides UNetDriver::KeepAliveTime (in seconds) for this beacon */
	UPROPERTY(Config)
	float BeaconKeepAliveTime;
	/** Allows net.ImmediateAckForPacketsWithoutBunches=0 to skip immediate acks for packets without bunches on this beacon's net driver */
	UPROPERTY(Config)
	bool bAllowNoImmediateAckForPacketsWithoutBunches;

	/** Net driver routing network traffic */
	UPROPERTY()
	TObjectPtr<UNetDriver> NetDriver;

	/** State of beacon */
	EBeaconState::Type BeaconState;
	/** Handle to the registered HandleNetworkFailure delegate */
	FDelegateHandle HandleNetworkFailureDelegateHandle;

	/** Name of definition to use when creating the net driver */
	FName NetDriverDefinitionName;

	/** Common initialization for all beacon types */
	ONLINESUBSYSTEMUTILS_API virtual bool InitBase();

	/** Notification that failure needs to be handled */
	UE_DEPRECATED(5.7, "Deprecated - Move to OnFailure(FBeaconFailureContext).")
	ONLINESUBSYSTEMUTILS_API virtual void OnFailure();

	ONLINESUBSYSTEMUTILS_API virtual void OnFailure(EBeaconFailureReason Reason, FStringView ErrorMessage);

	/** overridden to return that player controllers are capable of RPCs */
	ONLINESUBSYSTEMUTILS_API virtual bool HasNetOwner() const override;

	EBeaconFailureReason LastFailureReason = EBeaconFailureReason::Unknown;
	FString LastFailureMessage;
};
