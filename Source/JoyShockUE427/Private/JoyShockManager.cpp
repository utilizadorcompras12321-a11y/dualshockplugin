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
	bScanInFlight = false;
	NextScanTime.store(0.0, std::memory_order_relaxed); // scan on the first Update
}

void FJoyShockManager::Shutdown()
{
	if (!bStarted)
	{
		return;
	}
	bStarted = false;

	// The scan captures this manager and owns the JoyShockLibrary connection lock.
	// Wait for it to finish before disposing the library or destroying this manager.
	while (bScanInFlight)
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
		try
		{
			JslConnectDevices();
		}
		catch (...)
		{
			UE_LOG(LogTemp, Error, TEXT("JoyShock: unhandled exception during HID scan"));
		}
		NextScanTime.store(FPlatformTime::Seconds() + 2.0, std::memory_order_release);
		bScanInFlight = false;
	});
}

void FJoyShockManager::RequestRescan()
{
	NextScanTime.store(0.0, std::memory_order_release);
}

bool FJoyShockManager::Update(TArray<int32>& OutAdded, TArray<int32>& OutRemoved)
{
	if (!bStarted)
	{
		return false;
	}

	const double Now = FPlatformTime::Seconds();
	if (Now >= NextScanTime.load(std::memory_order_acquire) && !bScanInFlight)
	{
		// Keep hot-plug latency low even after the first controller is connected.
		KickScan();
	}

	// JslConnectDevices owns the library's exclusive connection lock while scanning.
	// Do not block Unreal's game thread waiting for that scan; sync on the next frame.
	if (bScanInFlight)
	{
		return false;
	}

	int Handles[GMaxHandles];
	const int32 Count = FMath::Clamp<int32>(JslGetConnectedDeviceHandles(Handles, GMaxHandles), 0, GMaxHandles);
	// The library stores devices in an unordered_map. Sort session handles so
	// initial Unreal ControllerIds are assigned deterministically.
	TArray<int32> ConnectedHandles;
	ConnectedHandles.Reserve(Count);
	for (int32 i = 0; i < Count; ++i)
	{
		ConnectedHandles.Add(Handles[i]);
	}
	ConnectedHandles.Sort();

	// Removed
	for (auto It = IdToHandle.CreateIterator(); It; ++It)
	{
		bool bStillThere = false;
		for (int32 i = 0; i < ConnectedHandles.Num(); ++i)
		{
			if (ConnectedHandles[i] == It.Value())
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
	for (int32 i = 0; i < ConnectedHandles.Num(); ++i)
	{
		bool bKnown = false;
		for (const TPair<int32, int32>& Pair : IdToHandle)
		{
			if (Pair.Value == ConnectedHandles[i])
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
		IdToHandle.Add(NewId, ConnectedHandles[i]);
		OutAdded.Add(NewId);

		if (CVarAutoCalibrate.GetValueOnGameThread() != 0)
		{
			JslSetAutomaticCalibration(ConnectedHandles[i], true);
		}
	}
	return true;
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
