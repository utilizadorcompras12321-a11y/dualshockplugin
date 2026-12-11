#pragma once

#include "CoreMinimal.h"
#include "IInputDeviceModule.h"

class FJoyShockManager;

class FDualShockPluginModule : public IInputDeviceModule
{
public:
	virtual void StartupModule() override;
	virtual void ShutdownModule() override;
	virtual TSharedPtr<class IInputDevice> CreateInputDevice(const TSharedRef<FGenericApplicationMessageHandler>& InMessageHandler) override;

	/** Null when the module is not loaded. */
	static FJoyShockManager* GetManager();

private:
	TUniquePtr<FJoyShockManager> Manager;
	TWeakPtr<class FJoyShockInputDevice> Device;
};
