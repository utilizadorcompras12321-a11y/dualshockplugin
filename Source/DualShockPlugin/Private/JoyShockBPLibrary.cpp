#include "JoyShockBPLibrary.h"
#include "DualShockPlugin.h"
#include "JoyShockManager.h"
#include "JoyShockLibrary.h"

namespace
{
	bool ResolveHandle(int32 ControllerId, int32& OutHandle)
	{
		FJoyShockManager* Manager = FDualShockPluginModule::GetManager();
		return Manager && Manager->TryGetHandle(ControllerId, OutHandle);
	}

	// JoyShockLibrary: right-handed, Y up, X right, Z towards the player.
	// Unreal:          left-handed,  Z up, X forward, Y right.
	// (Same conversion the UE5 JoyShockLibrary4Unreal plugin uses.)
	FVector GyroToUnreal(float X, float Y, float Z) { return FVector(-Z, X, -Y); }
	FVector AccelToUnreal(float X, float Y, float Z) { return FVector(Z, X, -Y); }
	FVector GravityToUnreal(float X, float Y, float Z) { return FVector(-Z, X, Y); }
}

TArray<int32> UJoyShockBPLibrary::GetConnectedControllerIds()
{
	TArray<int32> Ids;
	if (FJoyShockManager* Manager = FDualShockPluginModule::GetManager())
	{
		Manager->GetConnectedControllerIds(Ids);
	}
	return Ids;
}

bool UJoyShockBPLibrary::IsControllerConnected(int32 ControllerId)
{
	int32 Handle;
	return ResolveHandle(ControllerId, Handle);
}

EJoyShockControllerType UJoyShockBPLibrary::GetControllerType(int32 ControllerId)
{
	int32 Handle;
	if (!ResolveHandle(ControllerId, Handle))
	{
		return EJoyShockControllerType::Unknown;
	}
	switch (JslGetControllerType(Handle))
	{
	case JS_TYPE_JOYCON_LEFT:    return EJoyShockControllerType::JoyConLeft;
	case JS_TYPE_JOYCON_RIGHT:   return EJoyShockControllerType::JoyConRight;
	case JS_TYPE_PRO_CONTROLLER: return EJoyShockControllerType::ProController;
	case JS_TYPE_DS4:            return EJoyShockControllerType::DualShock4;
	case JS_TYPE_DS:             return EJoyShockControllerType::DualSense;
	default:                     return EJoyShockControllerType::Unknown;
	}
}

void UJoyShockBPLibrary::RescanControllers()
{
	if (FJoyShockManager* Manager = FDualShockPluginModule::GetManager())
	{
		Manager->RequestRescan();
	}
}

bool UJoyShockBPLibrary::GetMotionStateQuat(int32 ControllerId, FQuat& Orientation, FVector& Acceleration, FVector& Gravity)
{
	int32 Handle;
	if (!ResolveHandle(ControllerId, Handle))
	{
		Orientation = FQuat::Identity;
		Acceleration = Gravity = FVector::ZeroVector;
		return false;
	}
	const MOTION_STATE M = JslGetMotionState(Handle);
	Orientation = FQuat(M.quatZ, -M.quatX, -M.quatY, M.quatW);
	Orientation.Normalize();
	Acceleration = AccelToUnreal(M.accelX, M.accelY, M.accelZ);
	Gravity = GravityToUnreal(M.gravX, M.gravY, M.gravZ);
	return true;
}

bool UJoyShockBPLibrary::GetMotionState(int32 ControllerId, FRotator& Orientation, FVector& Acceleration, FVector& Gravity)
{
	FQuat Quat;
	const bool bOk = GetMotionStateQuat(ControllerId, Quat, Acceleration, Gravity);
	Orientation = Quat.Rotator();
	return bOk;
}

bool UJoyShockBPLibrary::GetGyro(int32 ControllerId, FVector& Gyro)
{
	int32 Handle;
	if (!ResolveHandle(ControllerId, Handle))
	{
		Gyro = FVector::ZeroVector;
		return false;
	}
	const IMU_STATE S = JslGetIMUState(Handle);
	Gyro = GyroToUnreal(S.gyroX, S.gyroY, S.gyroZ);
	return true;
}

bool UJoyShockBPLibrary::GetAndFlushAccumulatedGyro(int32 ControllerId, FVector& Gyro)
{
	int32 Handle;
	if (!ResolveHandle(ControllerId, Handle))
	{
		Gyro = FVector::ZeroVector;
		return false;
	}
	float X = 0.f, Y = 0.f, Z = 0.f;
	JslGetAndFlushAccumulatedGyro(Handle, X, Y, Z);
	Gyro = GyroToUnreal(X, Y, Z);
	return true;
}

void UJoyShockBPLibrary::SetGyroSpace(int32 ControllerId, EJoyShockGyroSpace GyroSpace)
{
	int32 Handle;
	if (ResolveHandle(ControllerId, Handle))
	{
		JslSetGyroSpace(Handle, static_cast<int32>(GyroSpace));
	}
}

void UJoyShockBPLibrary::SetAutomaticCalibration(int32 ControllerId, bool bEnabled)
{
	int32 Handle;
	if (ResolveHandle(ControllerId, Handle)) { JslSetAutomaticCalibration(Handle, bEnabled); }
}

void UJoyShockBPLibrary::StartContinuousCalibration(int32 ControllerId)
{
	int32 Handle;
	if (ResolveHandle(ControllerId, Handle)) { JslStartContinuousCalibration(Handle); }
}

void UJoyShockBPLibrary::PauseContinuousCalibration(int32 ControllerId)
{
	int32 Handle;
	if (ResolveHandle(ControllerId, Handle)) { JslPauseContinuousCalibration(Handle); }
}

void UJoyShockBPLibrary::ResetContinuousCalibration(int32 ControllerId)
{
	int32 Handle;
	if (ResolveHandle(ControllerId, Handle)) { JslResetContinuousCalibration(Handle); }
}

bool UJoyShockBPLibrary::GetTouchState(int32 ControllerId, bool& bTouch0Down, FVector2D& Touch0, bool& bTouch1Down, FVector2D& Touch1)
{
	bTouch0Down = bTouch1Down = false;
	Touch0 = Touch1 = FVector2D::ZeroVector;

	int32 Handle;
	if (!ResolveHandle(ControllerId, Handle))
	{
		return false;
	}

	int SizeX = 0, SizeY = 0;
	if (!JslGetTouchpadDimension(Handle, SizeX, SizeY) || SizeX <= 0 || SizeY <= 0)
	{
		return false; // this controller has no touchpad
	}

	const TOUCH_STATE T = JslGetTouchState(Handle, false);
	bTouch0Down = T.t0Down;
	bTouch1Down = T.t1Down;
	// JoyShockLibrary already normalises touch coordinates to 0..1 while parsing HID reports.
	Touch0 = FVector2D(T.t0X, T.t0Y);
	Touch1 = FVector2D(T.t1X, T.t1Y);
	return true;
}

void UJoyShockBPLibrary::SetLightColor(int32 ControllerId, FLinearColor Color)
{
	int32 Handle;
	if (ResolveHandle(ControllerId, Handle))
	{
		const FColor C = Color.ToFColor(true);
		JslSetLightColour(Handle, (C.R << 16) | (C.G << 8) | C.B);
	}
}

void UJoyShockBPLibrary::SetRumble(int32 ControllerId, float SmallMotor, float BigMotor)
{
	int32 Handle;
	if (ResolveHandle(ControllerId, Handle))
	{
		JslSetRumble(Handle, FMath::Clamp(FMath::RoundToInt(SmallMotor * 255.f), 0, 255), FMath::Clamp(FMath::RoundToInt(BigMotor * 255.f), 0, 255));
	}
}
