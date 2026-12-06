#include "JoyShockManager.h"
#include "Async/Async.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HAL/IConsoleManager.h"
#include "JoyShockLibrary.h"

static TAutoConsoleVariable<int32> CVarControllerIdOffset(
	TEXT("joyshock.ControllerIdOffset"), 0,
	TEXT("First Unreal ControllerId given to JoyShock controllers. Raise it if XInput pads should keep ids 0..3."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarAutoCalibrate(
	TEXT("joyshock.AutoCalibrate"), 1,
	TEXT("1 = enable JoyShockLibrary automatic gyro calibration on every newly connected controller."),
	ECVF_Default);

static const int32 GMaxHandles = 16;

void FJoyShockManager::Startup()
{
	bStarted = true;
	NextScanTime = 0.0; // scan on the first Update
}

void FJoyShockManager::Shutdown()
{
	if (!bStarted)
	{
		return;
	}
	bStarted = false;

	// Never dispose while a background scan still holds the library lock.
	const double Deadline = FPlatformTime::Seconds() + 3.0;
	while (bScanInFlight && FPlatformTime::Seconds() < Deadline)
	{
		FPlatformProcess::Sleep(0.01f);
	}

	JslDisconnectAndDisposeAll();
	IdToHandle.Empty();
}

void FJoyShockManager::KickScan()
{
	if (bScanInFlight)
	{
		return;
	}
	bScanInFlight = true;
	Async(EAsyncExecution::ThreadPool, [this]()
	{
		JslConnectDevices();
		bScanInFlight = false;
	});
}

void FJoyShockManager::RequestRescan()
{
	NextScanTime = 0.0;
}

void FJoyShockManager::Update(TArray<int32>& OutAdded, TArray<int32>& OutRemoved)
{
	if (!bStarted)
	{
		return;
	}

	const double Now = FPlatformTime::Seconds();
	if (Now >= NextScanTime && !bScanInFlight)
	{
		// Scanning briefly takes the library lock, so scan often while nothing is connected (fast pick-up)
		// and rarely afterwards (hot-plugging a second pad).
		NextScanTime = Now + (IdToHandle.Num() == 0 ? 2.0 : 6.0);
		KickScan();
	}

	int Handles[GMaxHandles];
	const int32 Count = FMath::Clamp<int32>(JslGetConnectedDeviceHandles(Handles, GMaxHandles), 0, GMaxHandles);

	// Removed
	for (auto It = IdToHandle.CreateIterator(); It; ++It)
	{
		bool bStillThere = false;
		for (int32 i = 0; i < Count; ++i)
		{
			if (Handles[i] == It.Value())
			{
				bStillThere = true;
				break;
			}
		}
		if (!bStillThere)
		{
			OutRemoved.Add(It.Key());
			It.RemoveCurrent();
		}
	}

	// Added
	for (int32 i = 0; i < Count; ++i)
	{
		bool bKnown = false;
		for (const TPair<int32, int32>& Pair : IdToHandle)
		{
			if (Pair.Value == Handles[i])
			{
				bKnown = true;
				break;
			}
		}
		if (bKnown)
		{
			continue;
		}

		int32 NewId = FMath::Max(0, CVarControllerIdOffset.GetValueOnGameThread());
		while (IdToHandle.Contains(NewId))
		{
			++NewId;
		}
		IdToHandle.Add(NewId, Handles[i]);
		OutAdded.Add(NewId);

		if (CVarAutoCalibrate.GetValueOnGameThread() != 0)
		{
			JslSetAutomaticCalibration(Handles[i], true);
		}
	}
}

bool FJoyShockManager::TryGetHandle(int32 ControllerId, int32& OutHandle) const
{
	if (const int32* Found = IdToHandle.Find(ControllerId))
	{
		OutHandle = *Found;
		return true;
	}
	return false;
}

void FJoyShockManager::GetConnectedControllerIds(TArray<int32>& OutIds) const
{
	IdToHandle.GetKeys(OutIds);
	OutIds.Sort();
}
