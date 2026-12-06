#pragma once

#include "CoreMinimal.h"
#include "IInputDevice.h"
#include "GenericPlatform/GenericApplicationMessageHandler.h"
#include "GenericPlatform/IInputInterface.h"

class FJoyShockManager;

/** Feeds JoyShock controllers into Unreal as regular gamepads (same events XInput pads produce). */
class FJoyShockInputDevice : public IInputDevice
{
public:
	static const int32 NumDigitalKeys = 31;

	explicit FJoyShockInputDevice(const TSharedRef<FGenericApplicationMessageHandler>& InMessageHandler);
	virtual ~FJoyShockInputDevice() {}

	virtual void Tick(float DeltaTime) override {}
	virtual void SendControllerEvents() override;
	virtual void SetMessageHandler(const TSharedRef<FGenericApplicationMessageHandler>& InMessageHandler) override { MessageHandler = InMessageHandler; }
	virtual bool Exec(UWorld* InWorld, const TCHAR* Cmd, FOutputDevice& Ar) override { return false; }
	virtual void SetChannelValue(int32 ControllerId, FForceFeedbackChannelType ChannelType, float Value) override;
	virtual void SetChannelValues(int32 ControllerId, const FForceFeedbackValues& Values) override;

	// Not marked override on purpose: only present on some engine versions.
	virtual bool IsGamepadAttached() const;

private:
	struct FPadState
	{
		uint32 Digital = 0;
		double NextRepeat[NumDigitalKeys];
		float Axes[6];
		float Rumble[4]; // LeftLarge, LeftSmall, RightLarge, RightSmall
		FPadState()
		{
			for (double& D : NextRepeat) { D = 0.0; }
			for (float& A : Axes) { A = 0.f; }
			for (float& R : Rumble) { R = 0.f; }
		}
	};

	void ReleaseAll(int32 ControllerId, FPadState& Pad);
	void ApplyRumble(int32 ControllerId, const FPadState& Pad);

	TSharedRef<FGenericApplicationMessageHandler> MessageHandler;
	TMap<int32, FPadState> Pads;
	FName KeyNames[NumDigitalKeys];
	FName AxisNames[6];
};
