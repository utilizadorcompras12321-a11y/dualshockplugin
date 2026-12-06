#include "JoyShockUE427.h"
#include "JoyShockManager.h"
#include "JoyShockInputDevice.h"
#include "InputCoreTypes.h"
#include "Features/IModularFeatures.h"
#include "Modules/ModuleManager.h"

#define LOCTEXT_NAMESPACE "JoyShockUE427"

void FJoyShockUE427Module::StartupModule()
{
	// Extra buttons that have no slot in the standard gamepad layout. They show up in the Input Settings key
	// picker as "JoyShock ..." gamepad keys.
	static const struct { const TCHAR* Name; const TCHAR* Display; } Extra[] =
	{
		{ TEXT("JoyShock_Home"),            TEXT("JoyShock Home / PS") },
		{ TEXT("JoyShock_Capture_Touchpad"), TEXT("JoyShock Capture / Touchpad Click") },
		{ TEXT("JoyShock_Mic"),             TEXT("JoyShock Mic") },
		{ TEXT("JoyShock_SL"),              TEXT("JoyShock SL") },
		{ TEXT("JoyShock_SR"),              TEXT("JoyShock SR") },
		{ TEXT("JoyShock_FNL"),             TEXT("JoyShock FN Left") },
		{ TEXT("JoyShock_FNR"),             TEXT("JoyShock FN Right") },
	};
	for (const auto& E : Extra)
	{
		const FKey Key(E.Name);
		if (!EKeys::GetKeyDetails(Key).IsValid())
		{
			EKeys::AddKey(FKeyDetails(Key, FText::FromString(E.Display), FKeyDetails::GamepadKey));
		}
	}

	Manager = MakeUnique<FJoyShockManager>();
	Manager->Startup();

	IModularFeatures::Get().RegisterModularFeature(IInputDeviceModule::GetModularFeatureName(), this);
}

void FJoyShockUE427Module::ShutdownModule()
{
	IModularFeatures::Get().UnregisterModularFeature(IInputDeviceModule::GetModularFeatureName(), this);
	Device.Reset();
	if (Manager.IsValid())
	{
		Manager->Shutdown();
		Manager.Reset();
	}
}

TSharedPtr<IInputDevice> FJoyShockUE427Module::CreateInputDevice(const TSharedRef<FGenericApplicationMessageHandler>& InMessageHandler)
{
	TSharedPtr<FJoyShockInputDevice> NewDevice = MakeShareable(new FJoyShockInputDevice(InMessageHandler));
	Device = NewDevice;
	return NewDevice;
}

FJoyShockManager* FJoyShockUE427Module::GetManager()
{
	FJoyShockUE427Module* Module = FModuleManager::GetModulePtr<FJoyShockUE427Module>("JoyShockUE427");
	return Module ? Module->Manager.Get() : nullptr;
}

IMPLEMENT_MODULE(FJoyShockUE427Module, JoyShockUE427)

#undef LOCTEXT_NAMESPACE
