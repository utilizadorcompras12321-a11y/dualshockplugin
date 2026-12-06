#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "JoyShockBPLibrary.generated.h"

UENUM(BlueprintType)
enum class EJoyShockControllerType : uint8
{
	Unknown,
	JoyConLeft,
	JoyConRight,
	ProController,
	DualShock4,
	DualSense
};

UENUM(BlueprintType)
enum class EJoyShockGyroSpace : uint8
{
	/** No transformation: gyro exactly as the controller reports it. */
	Local,
	/** Uses the detected gravity direction to follow the way the player holds the controller. */
	World,
	/** Mix of local and world space: adaptive like World, robust like Local. */
	Player
};

/**
 * Blueprint access to gyro, motion, touchpad, lightbar and rumble of JoyShock controllers.
 * ControllerId is the same id the controller uses for normal Unreal gamepad input.
 *
 * Axis convention (Unreal space, X forward / Y right / Z up):
 *   Gyro (deg/s):  X = roll, Y = pitch, Z = yaw
 */
UCLASS()
class JOYSHOCKUE427_API UJoyShockBPLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	/** ControllerIds of all JoyShock controllers currently connected. */
	UFUNCTION(BlueprintCallable, Category = "JoyShock")
	static TArray<int32> GetConnectedControllerIds();

	UFUNCTION(BlueprintCallable, Category = "JoyShock")
	static bool IsControllerConnected(int32 ControllerId);

	UFUNCTION(BlueprintCallable, Category = "JoyShock")
	static EJoyShockControllerType GetControllerType(int32 ControllerId);

	/** Forces a device scan soon (scans also run automatically every few seconds). */
	UFUNCTION(BlueprintCallable, Category = "JoyShock")
	static void RescanControllers();

	// ---- Motion -----------------------------------------------------------------------------------------

	/** Absolute orientation (sensor fusion), acceleration without gravity, and the gravity vector. */
	UFUNCTION(BlueprintCallable, Category = "JoyShock|Motion")
	static bool GetMotionState(int32 ControllerId, FRotator& Orientation, FVector& Acceleration, FVector& Gravity);

	/** Same as GetMotionState but with the orientation as a quaternion (C++ only, FQuat is not a Blueprint type in 4.27). */
	static bool GetMotionStateQuat(int32 ControllerId, FQuat& Orientation, FVector& Acceleration, FVector& Gravity);

	/** Current angular velocity in degrees per second (X = roll, Y = pitch, Z = yaw). */
	UFUNCTION(BlueprintCallable, Category = "JoyShock|Motion")
	static bool GetGyro(int32 ControllerId, FVector& Gyro);

	/**
	 * Average angular velocity (deg/s) since this function was last called for this controller. Multiply by the
	 * frame delta time to get the rotation for the frame. This is the input to use for gyro aiming.
	 */
	UFUNCTION(BlueprintCallable, Category = "JoyShock|Motion")
	static bool GetAndFlushAccumulatedGyro(int32 ControllerId, FVector& Gyro);

	UFUNCTION(BlueprintCallable, Category = "JoyShock|Motion")
	static void SetGyroSpace(int32 ControllerId, EJoyShockGyroSpace GyroSpace);

	// ---- Calibration ------------------------------------------------------------------------------------

	/** Automatic calibration is enabled by default (console variable joyshock.AutoCalibrate). */
	UFUNCTION(BlueprintCallable, Category = "JoyShock|Calibration")
	static void SetAutomaticCalibration(int32 ControllerId, bool bEnabled);

	/** Hold the controller still, call Start, wait a couple of seconds, then call Pause. */
	UFUNCTION(BlueprintCallable, Category = "JoyShock|Calibration")
	static void StartContinuousCalibration(int32 ControllerId);

	UFUNCTION(BlueprintCallable, Category = "JoyShock|Calibration")
	static void PauseContinuousCalibration(int32 ControllerId);

	UFUNCTION(BlueprintCallable, Category = "JoyShock|Calibration")
	static void ResetContinuousCalibration(int32 ControllerId);

	// ---- Touchpad ---------------------------------------------------------------------------------------

	/** Touch positions normalised to 0..1 (0,0 = top left). Only DualShock 4 / DualSense have a touchpad. */
	UFUNCTION(BlueprintCallable, Category = "JoyShock|Touchpad")
	static bool GetTouchState(int32 ControllerId, bool& bTouch0Down, FVector2D& Touch0, bool& bTouch1Down, FVector2D& Touch1);

	// ---- Output -----------------------------------------------------------------------------------------

	/** Lightbar colour (DualShock 4 / DualSense; ignored by other controllers). */
	UFUNCTION(BlueprintCallable, Category = "JoyShock|Output")
	static void SetLightColor(int32 ControllerId, FLinearColor Color);

	/** Direct rumble, 0..1 per motor. Normal Unreal force feedback also works. */
	UFUNCTION(BlueprintCallable, Category = "JoyShock|Output")
	static void SetRumble(int32 ControllerId, float SmallMotor, float BigMotor);
};
