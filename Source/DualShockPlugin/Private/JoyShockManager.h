#pragma once

#include "CoreMinimal.h"
#include "HAL/ThreadSafeBool.h"
#include <atomic>

/**
 * Owns the connection to JoyShockLibrary: periodic background device scans, and the mapping between
 * JoyShockLibrary device handles and Unreal ControllerIds. Everything except the background scan runs on
 * the game thread.
 */
class FJoyShockManager
{
public:
	void Startup();
	void Shutdown();

	/** Game thread. Syncs the handle list; reports ControllerIds that appeared / disappeared since last call. */
	bool Update(TArray<int32>& OutAdded, TArray<int32>& OutRemoved);

	/** Asks for a device scan as soon as possible (the scan itself runs on a worker thread). */
	void RequestRescan();

	bool TryGetHandle(int32 ControllerId, int32& OutHandle) const;
	void GetConnectedControllerIds(TArray<int32>& OutIds) const;

private:
	void KickScan();

	TMap<int32, int32> IdToHandle; // Unreal ControllerId -> JoyShockLibrary handle
	FThreadSafeBool bScanInFlight;
	std::atomic<double> NextScanTime{ 0.0 };
	bool bStarted = false;
};
