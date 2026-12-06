#include "JoyShockInputDevice.h"
#include "JoyShockManager.h"
#include "JoyShockUE427.h"
#include "JoyShockLibrary.h"
#include "HAL/PlatformTime.h"

namespace
{
	// Digital key slots, in this order. Names are filled in the constructor.
	enum EDigitalSlot
	{
		DPadUp, DPadDown, DPadLeft, DPadRight,
		SpecialRight, SpecialLeft, LeftThumb, RightThumb, LeftShoulder, RightShoulder,
		FaceBottom, FaceRight, FaceLeft, FaceTop,
		LTriggerThreshold, RTriggerThreshold,
		LStickUp, LStickDown, LStickLeft, LStickRight,
		RStickUp, RStickDown, RStickLeft, RStickRight,
		Home, CaptureTouchpad, Mic, SL, SR, FNL, FNR
	};

	// JoyShockLibrary button bit -> our slot
	struct FBitMap { int32 Bit; int32 Slot; };
	const FBitMap GBitMap[] =
	{
		{ JSOFFSET_UP, DPadUp }, { JSOFFSET_DOWN, DPadDown }, { JSOFFSET_LEFT, DPadLeft }, { JSOFFSET_RIGHT, DPadRight },
		{ JSOFFSET_PLUS, SpecialRight }, { JSOFFSET_MINUS, SpecialLeft },
		{ JSOFFSET_LCLICK, LeftThumb }, { JSOFFSET_RCLICK, RightThumb },
		{ JSOFFSET_L, LeftShoulder }, { JSOFFSET_R, RightShoulder },
		{ JSOFFSET_S, FaceBottom }, { JSOFFSET_E, FaceRight }, { JSOFFSET_W, FaceLeft }, { JSOFFSET_N, FaceTop },
		{ JSOFFSET_HOME, Home }, { JSOFFSET_CAPTURE, CaptureTouchpad }, { JSOFFSET_MIC, Mic },
		{ JSOFFSET_SL, SL }, { JSOFFSET_SR, SR }, { JSOFFSET_FNL, FNL }, { JSOFFSET_FNR, FNR },
	};

	const float GTriggerThreshold = 0.12f; // same as XInput (30/255)
	const float GStickThreshold = 0.5f;
	const float GInitialRepeatDelay = 0.2f;
	const float GRepeatDelay = 0.1f;
}

FJoyShockInputDevice::FJoyShockInputDevice(const TSharedRef<FGenericApplicationMessageHandler>& InMessageHandler)
	: MessageHandler(InMessageHandler)
{
	KeyNames[DPadUp] = FGamepadKeyNames::DPadUp;
	KeyNames[DPadDown] = FGamepadKeyNames::DPadDown;
	KeyNames[DPadLeft] = FGamepadKeyNames::DPadLeft;
	KeyNames[DPadRight] = FGamepadKeyNames::DPadRight;
	KeyNames[SpecialRight] = FGamepadKeyNames::SpecialRight;
	KeyNames[SpecialLeft] = FGamepadKeyNames::SpecialLeft;
	KeyNames[LeftThumb] = FGamepadKeyNames::LeftThumb;
	KeyNames[RightThumb] = FGamepadKeyNames::RightThumb;
	KeyNames[LeftShoulder] = FGamepadKeyNames::LeftShoulder;
	KeyNames[RightShoulder] = FGamepadKeyNames::RightShoulder;
	KeyNames[FaceBottom] = FGamepadKeyNames::FaceButtonBottom;
	KeyNames[FaceRight] = FGamepadKeyNames::FaceButtonRight;
	KeyNames[FaceLeft] = FGamepadKeyNames::FaceButtonLeft;
	KeyNames[FaceTop] = FGamepadKeyNames::FaceButtonTop;
	KeyNames[LTriggerThreshold] = FGamepadKeyNames::LeftTriggerThreshold;
	KeyNames[RTriggerThreshold] = FGamepadKeyNames::RightTriggerThreshold;
	KeyNames[LStickUp] = FGamepadKeyNames::LeftStickUp;
	KeyNames[LStickDown] = FGamepadKeyNames::LeftStickDown;
	KeyNames[LStickLeft] = FGamepadKeyNames::LeftStickLeft;
	KeyNames[LStickRight] = FGamepadKeyNames::LeftStickRight;
	KeyNames[RStickUp] = FGamepadKeyNames::RightStickUp;
	KeyNames[RStickDown] = FGamepadKeyNames::RightStickDown;
	KeyNames[RStickLeft] = FGamepadKeyNames::RightStickLeft;
	KeyNames[RStickRight] = FGamepadKeyNames::RightStickRight;
	KeyNames[Home] = FName(TEXT("JoyShock_Home"));
	KeyNames[CaptureTouchpad] = FName(TEXT("JoyShock_Capture_Touchpad"));
	KeyNames[Mic] = FName(TEXT("JoyShock_Mic"));
	KeyNames[SL] = FName(TEXT("JoyShock_SL"));
	KeyNames[SR] = FName(TEXT("JoyShock_SR"));
	KeyNames[FNL] = FName(TEXT("JoyShock_FNL"));
	KeyNames[FNR] = FName(TEXT("JoyShock_FNR"));

	AxisNames[0] = FGamepadKeyNames::LeftAnalogX;
	AxisNames[1] = FGamepadKeyNames::LeftAnalogY;
	AxisNames[2] = FGamepadKeyNames::RightAnalogX;
	AxisNames[3] = FGamepadKeyNames::RightAnalogY;
	AxisNames[4] = FGamepadKeyNames::LeftTriggerAnalog;
	AxisNames[5] = FGamepadKeyNames::RightTriggerAnalog;
}

bool FJoyShockInputDevice::IsGamepadAttached() const
{
	return Pads.Num() > 0;
}

void FJoyShockInputDevice::ReleaseAll(int32 ControllerId, FPadState& Pad)
{
	for (int32 Slot = 0; Slot < NumDigitalKeys; ++Slot)
	{
		if (Pad.Digital & (1u << Slot))
		{
			MessageHandler->OnControllerButtonReleased(KeyNames[Slot], ControllerId, false);
		}
	}
	for (int32 Axis = 0; Axis < 6; ++Axis)
	{
		if (Pad.Axes[Axis] != 0.f)
		{
			MessageHandler->OnControllerAnalog(AxisNames[Axis], ControllerId, 0.f);
		}
	}
	Pad = FPadState();
}

void FJoyShockInputDevice::SendControllerEvents()
{
	// Looked up every time so a device that outlives the module never touches a dead manager.
	FJoyShockManager* Manager = FJoyShockUE427Module::GetManager();
	if (!Manager)
	{
		return;
	}

	TArray<int32> Added, Removed;
	if (!Manager->Update(Added, Removed))
	{
		return; // the scan owns the library lock; never stall the game thread on HID enumeration
	}

	for (int32 Id : Removed)
	{
		if (FPadState* Pad = Pads.Find(Id))
		{
			ReleaseAll(Id, *Pad);
			Pads.Remove(Id);
		}
	}
	for (int32 Id : Added)
	{
		Pads.FindOrAdd(Id);
	}

	const double Now = FPlatformTime::Seconds();

	for (TPair<int32, FPadState>& Pair : Pads)
	{
		const int32 ControllerId = Pair.Key;
		FPadState& Pad = Pair.Value;

		int32 Handle = 0;
		if (!Manager->TryGetHandle(ControllerId, Handle))
		{
			continue;
		}

		const JOY_SHOCK_STATE State = JslGetSimpleState(Handle);

		// --- digital state ---
		uint32 NewDigital = 0;
		for (const FBitMap& M : GBitMap)
		{
			if (State.buttons & (1 << M.Bit))
			{
				NewDigital |= (1u << M.Slot);
			}
		}
		if (State.lTrigger > GTriggerThreshold) { NewDigital |= (1u << LTriggerThreshold); }
		if (State.rTrigger > GTriggerThreshold) { NewDigital |= (1u << RTriggerThreshold); }
		if (State.stickLY > GStickThreshold)  { NewDigital |= (1u << LStickUp); }
		if (State.stickLY < -GStickThreshold) { NewDigital |= (1u << LStickDown); }
		if (State.stickLX < -GStickThreshold) { NewDigital |= (1u << LStickLeft); }
		if (State.stickLX > GStickThreshold)  { NewDigital |= (1u << LStickRight); }
		if (State.stickRY > GStickThreshold)  { NewDigital |= (1u << RStickUp); }
		if (State.stickRY < -GStickThreshold) { NewDigital |= (1u << RStickDown); }
		if (State.stickRX < -GStickThreshold) { NewDigital |= (1u << RStickLeft); }
		if (State.stickRX > GStickThreshold)  { NewDigital |= (1u << RStickRight); }

		for (int32 Slot = 0; Slot < NumDigitalKeys; ++Slot)
		{
			const uint32 Mask = 1u << Slot;
			const bool bWas = (Pad.Digital & Mask) != 0;
			const bool bIs = (NewDigital & Mask) != 0;

			if (bIs && !bWas)
			{
				MessageHandler->OnControllerButtonPressed(KeyNames[Slot], ControllerId, false);
				Pad.NextRepeat[Slot] = Now + GInitialRepeatDelay;
			}
			else if (!bIs && bWas)
			{
				MessageHandler->OnControllerButtonReleased(KeyNames[Slot], ControllerId, false);
			}
			else if (bIs && Now >= Pad.NextRepeat[Slot])
			{
				MessageHandler->OnControllerButtonPressed(KeyNames[Slot], ControllerId, true);
				Pad.NextRepeat[Slot] = Now + GRepeatDelay;
			}
		}
		Pad.Digital = NewDigital;

		// --- analog state (only on change) ---
		const float NewAxes[6] = { State.stickLX, State.stickLY, State.stickRX, State.stickRY, State.lTrigger, State.rTrigger };
		for (int32 Axis = 0; Axis < 6; ++Axis)
		{
			if (NewAxes[Axis] != Pad.Axes[Axis])
			{
				Pad.Axes[Axis] = NewAxes[Axis];
				MessageHandler->OnControllerAnalog(AxisNames[Axis], ControllerId, NewAxes[Axis]);
			}
		}
	}
}

void FJoyShockInputDevice::ApplyRumble(int32 ControllerId, const FPadState& Pad)
{
	FJoyShockManager* Manager = FJoyShockUE427Module::GetManager();
	int32 Handle = 0;
	if (!Manager || !Manager->TryGetHandle(ControllerId, Handle))
	{
		return;
	}
	// Unreal's standard gamepad channels map the low-frequency motor to LEFT_LARGE
	// and the high-frequency motor to RIGHT_SMALL (the XInput two-motor layout).
	const float Big = Pad.Rumble[0];
	const float Small = Pad.Rumble[3];
	JslSetRumble(Handle, FMath::Clamp(FMath::RoundToInt(Small * 255.f), 0, 255), FMath::Clamp(FMath::RoundToInt(Big * 255.f), 0, 255));
}

void FJoyShockInputDevice::SetChannelValue(int32 ControllerId, FForceFeedbackChannelType ChannelType, float Value)
{
	FPadState* Pad = Pads.Find(ControllerId);
	if (!Pad)
	{
		return;
	}
	int32 Index = -1;
	switch (ChannelType)
	{
	case FForceFeedbackChannelType::LEFT_LARGE:  Index = 0; break;
	case FForceFeedbackChannelType::LEFT_SMALL:  Index = 1; break;
	case FForceFeedbackChannelType::RIGHT_LARGE: Index = 2; break;
	case FForceFeedbackChannelType::RIGHT_SMALL: Index = 3; break;
	default: break;
	}
	if (Index >= 0 && Pad->Rumble[Index] != Value)
	{
		Pad->Rumble[Index] = Value;
		ApplyRumble(ControllerId, *Pad);
	}
}

void FJoyShockInputDevice::SetChannelValues(int32 ControllerId, const FForceFeedbackValues& Values)
{
	FPadState* Pad = Pads.Find(ControllerId);
	if (!Pad)
	{
		return;
	}
	Pad->Rumble[0] = Values.LeftLarge;
	Pad->Rumble[1] = Values.LeftSmall;
	Pad->Rumble[2] = Values.RightLarge;
	Pad->Rumble[3] = Values.RightSmall;
	ApplyRumble(ControllerId, *Pad);
}
