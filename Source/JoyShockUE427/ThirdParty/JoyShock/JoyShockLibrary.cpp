// JoyShockLibrary.cpp : Defines the exported functions for the DLL application.
//

#include "JoyShockLibrary.h"
#include <bitset>
#include <algorithm>
#include "hidapi.h"
#include <chrono>
#include <thread>
#include <shared_mutex>
#include <mutex>
#include <string>
#include <utility>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <atomic>
#include "GamepadMotion.hpp"
#include "JoyShock.inl"
#include "InputHelpers.inl"

std::shared_timed_mutex _callbackLock;
std::shared_timed_mutex _connectedLock;
std::mutex _scanLock;
void(*_pollCallback)(int, JOY_SHOCK_STATE, JOY_SHOCK_STATE, IMU_STATE, IMU_STATE, float) = nullptr;
void(*_pollTouchCallback)(int, TOUCH_STATE, TOUCH_STATE, float) = nullptr;
void(*_connectCallback)(int) = nullptr;
void(*_disconnectCallback)(int, bool) = nullptr;
std::unordered_map<int, JoyShock*> _joyshocks;
std::unordered_map<std::string, JoyShock*> _byPath;
// https://stackoverflow.com/questions/41206861/atomic-increment-and-return-counter
static std::atomic<int> _joyshockHandleCounter;

// Handles identify a connection session, not a physical path. A controller that
// disconnects and reconnects on the same HID path must receive a fresh handle so
// the Unreal input manager can observe the removal and subsequent addition.
static int GetUniqueHandle(const std::string& /*path*/)
{
	return _joyshockHandleCounter.fetch_add(1, std::memory_order_relaxed);
}

// https://stackoverflow.com/questions/25144887/map-unordered-map-prefer-find-and-then-at-or-try-at-catch-out-of-range
// not thread-safe -- because you probably want to do something with the object you get out of it, I've left locking to the caller
static JoyShock* GetJoyShockFromHandle(int handle) {
	auto iter = _joyshocks.find(handle);

	if (iter != _joyshocks.end())
	{
		return iter->second;
		// iter is item pair in the map. The value will be accessible as `iter->second`.
	}
	return nullptr;
}

void pollIndividualLoop(JoyShock* jc)
{
	if (jc == nullptr)
	{
		return;
	}

	if (jc->handle == nullptr)
	{
		jc->thread_finished.store(true, std::memory_order_release);
		return;
	}

	hid_set_nonblocking(jc->handle, 0);

	int numTimeOuts = 0;
	int numReadErrors = 0;
	int numNoIMU = 0;
	bool hasIMU = false;
	bool bDisconnected = false;
	bool bTimedOut = false;
	int noIMULimit = 67;

	switch (jc->controller_type)
	{
	case ControllerType::s_ds4:
	case ControllerType::s_ds:
		noIMULimit = 250;
		break;
	case ControllerType::n_switch:
	default:
		noIMULimit = 67;
		break;
	}

	while (!jc->cancel_thread.load(std::memory_order_acquire))
	{
		unsigned char buf[64];
		memset(buf, 0, sizeof(buf));

		const int res = hid_read_timeout(jc->handle, buf, sizeof(buf), 1000);

		if (res < 0)
		{
			// A short burst of failed overlapped reads is not proof that the
			// controller was unplugged. Bluetooth HID can briefly fail while the
			// Windows device stack recovers; allow a sustained failure window
			// before retiring the handle, while keeping successful reads as reset.
			++numReadErrors;
			if (numReadErrors < 20)
			{
				std::this_thread::sleep_for(std::chrono::milliseconds(100));
				continue;
			}
			bDisconnected = true;
			break;
		}

		numReadErrors = 0;

		if (res == 0)
		{
			++numTimeOuts;
			if (numTimeOuts >= 10)
			{
				bDisconnected = true;
				bTimedOut = true;
				break;
			}

			if (jc->controller_type == ControllerType::n_switch)
			{
				std::lock_guard<std::mutex> ioLock(jc->modifying_lock);
				if (jc->is_usb)
				{
					if (jc->init_usb())
					{
						numTimeOuts = 0;
					}
				}
				else if (jc->init_bt())
				{
					numTimeOuts = 0;
				}
			}
			continue;
		}

		numTimeOuts = 0;

		JOY_SHOCK_STATE currentState = {};
		JOY_SHOCK_STATE previousState = {};
		IMU_STATE currentIMU = {};
		IMU_STATE previousIMU = {};
		TOUCH_STATE currentTouch = {};
		TOUCH_STATE previousTouch = {};
		float deltaTime = 0.0f;
		bool bHasUpdate = false;

		{
			std::unique_lock<std::shared_timed_mutex> stateLock(jc->state_lock);
			if (handle_input(jc, buf, res, hasIMU))
			{
				currentState = jc->simple_state;
				previousState = jc->last_simple_state;
				currentIMU = jc->get_transformed_imu_state(jc->imu_state);
				previousIMU = jc->get_transformed_imu_state(jc->last_imu_state);
				currentTouch = jc->touch_state;
				previousTouch = jc->last_touch_state;
				deltaTime = jc->delta_time;
				jc->push_cumulative_gyro(currentIMU.gyroX, currentIMU.gyroY, currentIMU.gyroZ);
				bHasUpdate = true;
			}
		}

		if (!bHasUpdate)
		{
			continue;
		}

		{
			std::shared_lock<std::shared_timed_mutex> callbackLock(_callbackLock);
			try
			{
				if (_pollCallback != nullptr)
				{
					_pollCallback(jc->intHandle, currentState, previousState, currentIMU, previousIMU, deltaTime);
				}
				if (jc->controller_type != ControllerType::n_switch && _pollTouchCallback != nullptr)
				{
					_pollTouchCallback(jc->intHandle, currentTouch, previousTouch, deltaTime);
				}
			}
			catch (...)
			{
				printf("JoyShockLibrary: controller callback threw an exception\n");
			}
		}

		if (!hasIMU)
		{
			++numNoIMU;
			if (numNoIMU >= noIMULimit)
			{
				memset(buf, 0, sizeof(buf));
				{
					std::lock_guard<std::mutex> ioLock(jc->modifying_lock);
					jc->enable_IMU(buf, sizeof(buf));
				}
				numNoIMU = 0;
			}
		}
		else
		{
			numNoIMU = 0;
		}

	}

	const int intHandle = jc->intHandle;
	if (bDisconnected)
	{
		std::shared_lock<std::shared_timed_mutex> callbackLock(_callbackLock);
		try
		{
			if (_disconnectCallback != nullptr)
			{
				_disconnectCallback(intHandle, bTimedOut);
			}
		}
		catch (...)
		{
			printf("JoyShockLibrary: disconnect callback threw an exception\n");
		}
	}

	// The worker never erases or deletes its JoyShock object. The next connection scan
	// joins this completed thread and owns all map/object cleanup.
	jc->thread_finished.store(true, std::memory_order_release);
}

int JslConnectDevices()
{
	// Only one enumeration/teardown operation may run at a time. Device state
	// getters do not take this lock, so they remain responsive during HID scans.
	std::unique_lock<std::mutex> scanLock(_scanLock);

	std::unordered_set<std::string> activePaths;
	std::vector<JoyShock*> pendingInitialisation;

	// Reap completed workers and take a snapshot of active paths under the
	// connection lock. Never hold this lock while asking Windows to enumerate,
	// open, or initialise HID devices.
	{
		std::unique_lock<std::shared_timed_mutex> connectionLock(_connectedLock);
		for (auto it = _joyshocks.begin(); it != _joyshocks.end();)
		{
			JoyShock* jc = it->second;
			if (jc->thread_finished.load(std::memory_order_acquire))
			{
				if (jc->thread != nullptr)
				{
					if (jc->thread->joinable())
					{
						jc->thread->join();
					}
					delete jc->thread;
					jc->thread = nullptr;
				}
				_byPath.erase(jc->path);
				delete jc;
				it = _joyshocks.erase(it);
			}
			else
			{
				if (jc->thread == nullptr && !jc->initialised)
				{
					pendingInitialisation.push_back(jc);
				}
				++it;
			}
		}

		activePaths.reserve(_byPath.size());
		for (const auto& entry : _byPath)
		{
			activePaths.insert(entry.first);
		}
	}

	const int initResult = hid_init();
	if (initResult != 0)
	{
		printf("JoyShockLibrary: hid_init failed\n");
		std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
		return static_cast<int>(_joyshocks.size());
	}

	struct hid_device_info* devs = hid_enumerate(0x0, 0x0);
	if (devs != nullptr)
	{
		std::vector<std::pair<struct hid_device_info*, std::string>> candidates;
		for (struct hid_device_info* cur_dev = devs; cur_dev != nullptr; cur_dev = cur_dev->next)
		{
			bool isSupported = false;
			switch (cur_dev->vendor_id)
			{
			case JOYCON_VENDOR:
				isSupported = cur_dev->product_id == JOYCON_L_BT ||
					cur_dev->product_id == JOYCON_R_BT ||
					cur_dev->product_id == PRO_CONTROLLER ||
					cur_dev->product_id == JOYCON_CHARGING_GRIP;
				break;
			case DS_VENDOR:
				// Open only the actual gamepad top-level collection. Sony devices can expose
				// additional HID collections (audio/vendor data) with the same VID/PID.
				isSupported = cur_dev->usage_page == 0x01 &&
					(cur_dev->usage == 0x05 || cur_dev->usage == 0x04) &&
					(cur_dev->product_id == DS4_USB ||
					cur_dev->product_id == DS4_USB_V2 ||
					cur_dev->product_id == DS4_USB_DONGLE ||
					cur_dev->product_id == DS4_BT ||
					cur_dev->product_id == DS_USB ||
					cur_dev->product_id == DS_USB_V2);
				break;
			case BROOK_DS4_VENDOR:
				isSupported = cur_dev->product_id == BROOK_DS4_USB;
				break;
			default:
				break;
			}

			if (!isSupported || cur_dev->path == nullptr)
			{
				continue;
			}

			const std::string path(cur_dev->path);
			// Deduplicate HID collections by path and exclude already active devices.
			if (!activePaths.insert(path).second)
			{
				continue;
			}
			candidates.emplace_back(cur_dev, path);
		}

		// HID enumeration order is implementation-dependent. Sort paths before
		// assigning session handles so player ordering is repeatable across launches.
		std::sort(candidates.begin(), candidates.end(),
			[](const std::pair<struct hid_device_info*, std::string>& a,
				const std::pair<struct hid_device_info*, std::string>& b)
			{
				return a.second < b.second;
			});

		for (const auto& candidate : candidates)
		{
			hid_device* handle = hid_open_path(candidate.first->path);
			if (handle == nullptr)
			{
				continue;
			}

			JoyShock* jc = new JoyShock(candidate.first, handle, GetUniqueHandle(candidate.second), candidate.second);
			pendingInitialisation.push_back(jc);
		}
		hid_free_enumeration(devs);
	}

	// Initialisation may perform feature-report exchanges or controller-specific
	// handshakes. Keep all of that outside _connectedLock so existing controllers
	// continue to deliver input while another device is being discovered.
	for (JoyShock* jc : pendingInitialisation)
	{
		std::lock_guard<std::mutex> ioLock(jc->modifying_lock);
		if (!jc->initialised)
		{
			if (jc->controller_type == ControllerType::s_ds4)
			{
				if (jc->transport_known)
				{
					// Do not guess the transport when HIDAPI reports UNKNOWN.
					// Sending a USB output report to a Bluetooth DS4 (or the
					// reverse) can leave the device connected but unusable.
					if (!jc->is_usb) jc->init_ds4_bt();
					else jc->init_ds4_usb();
				}
				else
				{
					// Start input polling first. handle_input() will identify the
					// transport from report 0x01 (USB) or 0x11 (Bluetooth).
					jc->initialised = true;
				}
			}
			else if (jc->controller_type == ControllerType::s_ds)
			{
				jc->initialised = true;
			}
			else if (jc->is_usb)
			{
				jc->init_usb();
			}
			else
			{
				jc->init_bt();
			}

			if (jc->initialised)
			{
				jc->last_polled = std::chrono::steady_clock::now();
				jc->delta_time = 0.0;
				jc->deviceNumber = 0;
			}
		}
	}

	std::vector<int> createdIds;
	int totalDevices = 0;
	{
		std::unique_lock<std::shared_timed_mutex> connectionLock(_connectedLock);

		// New objects are now fully constructed and initialised (or safely marked
		// for a later retry). Publish them only after their HID setup is complete.
		for (JoyShock* jc : pendingInitialisation)
		{
			if (_joyshocks.find(jc->intHandle) == _joyshocks.end())
			{
				_joyshocks.emplace(jc->intHandle, jc);
				_byPath.emplace(jc->path, jc);
				createdIds.push_back(jc->intHandle);
			}
		}

		std::vector<JoyShock*> toStart;
		for (const auto& entry : _joyshocks)
		{
			JoyShock* jc = entry.second;
			if (jc->thread == nullptr && jc->initialised)
			{
				toStart.push_back(jc);
			}
		}
		std::sort(toStart.begin(), toStart.end(),
			[](const JoyShock* a, const JoyShock* b) { return a->intHandle < b->intHandle; });

		int switchIndex = 1;
		int dualSenseIndex = 1;
		for (const auto& entry : _joyshocks)
		{
			const JoyShock* jc = entry.second;
			if (jc->thread != nullptr && jc->controller_type == ControllerType::n_switch) ++switchIndex;
			if (jc->thread != nullptr && jc->controller_type == ControllerType::s_ds) ++dualSenseIndex;
		}

		for (JoyShock* jc : toStart)
		{
			unsigned char buf[64] = {};

			if (jc->controller_type == ControllerType::n_switch)
			{
				jc->player_number = switchIndex++;
				buf[0] = static_cast<unsigned char>(jc->player_number);
				jc->send_subcommand(0x01, 0x30, buf, 1);
			}
			else if (jc->controller_type == ControllerType::s_ds)
			{
				jc->player_number = dualSenseIndex++;
				jc->set_ds5_rumble_light(0, 0, jc->led_r, jc->led_g, jc->led_b, jc->player_number);
			}
			else if (jc->controller_type == ControllerType::s_ds4 && jc->transport_known)
			{
				// Avoid issuing an output report before an UNKNOWN transport has
				// been identified by the first input packet.
				jc->set_ds4_rumble_light(0, 0, jc->led_r, jc->led_g, jc->led_b);
			}

			jc->thread = new std::thread(pollIndividualLoop, jc);
		}

		totalDevices = static_cast<int>(_joyshocks.size());
	}

	// Release the scan mutex before invoking external callbacks; callbacks may
	// legitimately request another scan or dispose the library.
	scanLock.unlock();
	{
		std::shared_lock<std::shared_timed_mutex> callbackLock(_callbackLock);
		if (_connectCallback != nullptr)
		{
			for (int newConnectionHandle : createdIds)
			{
				_connectCallback(newConnectionHandle);
			}
		}
	}

	return totalDevices;
}

int JslGetConnectedDeviceHandles(int* deviceHandleArray, int size)
{
	if (deviceHandleArray == nullptr || size <= 0)
	{
		return 0;
	}

	int i = 0;
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	for (const auto& pair : _joyshocks)
	{
		if (i >= size)
		{
			break;
		}

		JoyShock* jc = pair.second;
		if (jc == nullptr)
		{
			continue;
		}

		// initialised and thread_finished are atomic; thread is protected by
		// _connectedLock. Publish only fully initialized, active devices.
		if (!jc->initialised || jc->thread == nullptr ||
			jc->thread_finished.load(std::memory_order_acquire))
		{
			continue;
		}

		deviceHandleArray[i++] = pair.first;
	}
	return i;
}

void JslDisconnectAndDisposeAll()
{
	std::unique_lock<std::mutex> scanLock(_scanLock);

	// Stop callbacks before shutting down the polling workers.
	JslSetCallback(nullptr);
	JslSetTouchCallback(nullptr);
	JslSetConnectCallback(nullptr);
	JslSetDisconnectCallback(nullptr);

	std::vector<JoyShock*> devices;
	{
		std::unique_lock<std::shared_timed_mutex> lock(_connectedLock);
		devices.reserve(_joyshocks.size());
		for (const auto& pair : _joyshocks)
		{
			JoyShock* jc = pair.second;
			jc->cancel_thread.store(true, std::memory_order_release);
			devices.push_back(jc);
		}
	}

	// Join before deinitialising/closing HID handles or deleting JoyShock objects.
	// hid_read_timeout uses a finite timeout, so workers can observe cancellation.
	for (JoyShock* jc : devices)
	{
		if (jc->thread != nullptr)
		{
			if (jc->thread->joinable())
			{
				jc->thread->join();
			}
			delete jc->thread;
			jc->thread = nullptr;
		}
	}

	{
		std::unique_lock<std::shared_timed_mutex> lock(_connectedLock);
		for (JoyShock* jc : devices)
		{
			if (jc->controller_type == ControllerType::s_ds4)
			{
				// An UNKNOWN transport may belong to a Bluetooth DS4 that never
				// completed its initial report negotiation. Do not send a guessed
				// USB deinitialization report while closing that device.
				if (jc->transport_known)
				{
					if (jc->is_usb) jc->deinit_ds4_usb();
					else jc->deinit_ds4_bt();
				}
			}
			else if (jc->controller_type == ControllerType::s_ds)
			{
				// Stop DualSense rumble and restore its light state before closing the HID handle.
				jc->set_ds5_rumble_light(0, 0, jc->led_r, jc->led_g, jc->led_b, jc->player_number);
			}
			else if (jc->is_usb)
			{
				jc->deinit_usb();
			}
			delete jc;
		}
		_joyshocks.clear();
		_byPath.clear();
	}

	// Finalize HIDAPI only after every worker has stopped and every handle is closed.
	hid_exit();
}

bool JslStillConnected(int deviceId)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	return GetJoyShockFromHandle(deviceId) != nullptr;
}

// get buttons as bits in the following order, using North South East West to name face buttons to avoid ambiguity between Xbox and Nintendo layouts:
// 0x00001: up
// 0x00002: down
// 0x00004: left
// 0x00008: right
// 0x00010: plus
// 0x00020: minus
// 0x00040: left stick click
// 0x00080: right stick click
// 0x00100: L
// 0x00200: R
// ZL and ZR are reported as analogue inputs (GetLeftTrigger, GetRightTrigger), because DS4 and XBox controllers use analogue triggers, but we also have them as raw buttons
// 0x00400: ZL
// 0x00800: ZR
// 0x01000: S
// 0x02000: E
// 0x04000: W
// 0x08000: N
// 0x10000: home / PS
// 0x20000: capture / touchpad-click
// 0x40000: SL
// 0x80000: SR
// if you want the whole state, this is the best way to do it
JOY_SHOCK_STATE JslGetSimpleState(int deviceId)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		std::shared_lock<std::shared_timed_mutex> stateLock(jc->state_lock);
		return jc->simple_state;
	}
	return {};
}
IMU_STATE JslGetIMUState(int deviceId)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		std::shared_lock<std::shared_timed_mutex> stateLock(jc->state_lock);
		return jc->get_transformed_imu_state(jc->imu_state);
	}
	return {};
}
MOTION_STATE JslGetMotionState(int deviceId)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		return jc->get_motion_state();
	}
	return {};
}
TOUCH_STATE JslGetTouchState(int deviceId, bool previous)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		std::shared_lock<std::shared_timed_mutex> stateLock(jc->state_lock);
		return previous ? jc->last_touch_state : jc->touch_state;
	}
	return {};
}

bool JslGetTouchpadDimension(int deviceId, int& sizeX, int& sizeY)
{
	sizeX = 0;
	sizeY = 0;
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc == nullptr)
	{
		return false;
	}

	if (jc->controller_type == ControllerType::s_ds4 || jc->controller_type == ControllerType::s_ds)
	{
		sizeX = 1920;
		sizeY = 943;
		return true;
	}
	return false;
}

int JslGetButtons(int deviceId)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		std::shared_lock<std::shared_timed_mutex> stateLock(jc->state_lock);
		return jc->simple_state.buttons;
	}
	return 0;
}

// get thumbsticks
float JslGetLeftX(int deviceId)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		std::shared_lock<std::shared_timed_mutex> stateLock(jc->state_lock);
		return jc->simple_state.stickLX;
	}
	return 0.0f;
}
float JslGetLeftY(int deviceId)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		std::shared_lock<std::shared_timed_mutex> stateLock(jc->state_lock);
		return jc->simple_state.stickLY;
	}
	return 0.0f;
}
float JslGetRightX(int deviceId)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		std::shared_lock<std::shared_timed_mutex> stateLock(jc->state_lock);
		return jc->simple_state.stickRX;
	}
	return 0.0f;
}
float JslGetRightY(int deviceId)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		std::shared_lock<std::shared_timed_mutex> stateLock(jc->state_lock);
		return jc->simple_state.stickRY;
	}
	return 0.0f;
}

// get triggers. Switch controllers don't have analogue triggers, but will report 0.0 or 1.0 so they can be used in the same way as others
float JslGetLeftTrigger(int deviceId)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		std::shared_lock<std::shared_timed_mutex> stateLock(jc->state_lock);
		return jc->simple_state.lTrigger;
	}
	return 0.0f;
}
float JslGetRightTrigger(int deviceId)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		std::shared_lock<std::shared_timed_mutex> stateLock(jc->state_lock);
		return jc->simple_state.rTrigger;
	}
	return 0.0f;
}

// get gyro
float JslGetGyroX(int deviceId)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		std::shared_lock<std::shared_timed_mutex> stateLock(jc->state_lock);
		return jc->get_transformed_imu_state(jc->imu_state).gyroX;
	}
	return 0.0f;
}
float JslGetGyroY(int deviceId)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		std::shared_lock<std::shared_timed_mutex> stateLock(jc->state_lock);
		return jc->get_transformed_imu_state(jc->imu_state).gyroY;
	}
	return 0.0f;
}
float JslGetGyroZ(int deviceId)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		std::shared_lock<std::shared_timed_mutex> stateLock(jc->state_lock);
		return jc->get_transformed_imu_state(jc->imu_state).gyroZ;
	}
	return 0.0f;
}

void JslGetAndFlushAccumulatedGyro(int deviceId, float& gyroX, float& gyroY, float& gyroZ)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		jc->get_and_flush_cumulative_gyro(gyroX, gyroY, gyroZ);
		return;
	}
	gyroX = gyroY = gyroZ = 0.f;
}

void JslSetGyroSpace(int deviceId, int gyroSpace)
{
	if (gyroSpace < 0) {
		gyroSpace = 0;
	}
	if (gyroSpace > 2) {
		gyroSpace = 2;
	}
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		jc->modifying_lock.lock();
		jc->gyroSpace = gyroSpace;
		jc->modifying_lock.unlock();
	}
}

// get accelerometor
float JslGetAccelX(int deviceId)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		std::shared_lock<std::shared_timed_mutex> stateLock(jc->state_lock);
		return jc->imu_state.accelX;
	}
	return 0.0f;
}
float JslGetAccelY(int deviceId)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		std::shared_lock<std::shared_timed_mutex> stateLock(jc->state_lock);
		return jc->imu_state.accelY;
	}
	return 0.0f;
}
float JslGetAccelZ(int deviceId)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		std::shared_lock<std::shared_timed_mutex> stateLock(jc->state_lock);
		return jc->imu_state.accelZ;
	}
	return 0.0f;
}

// get touchpad
int JslGetTouchId(int deviceId, bool secondTouch)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		std::shared_lock<std::shared_timed_mutex> stateLock(jc->state_lock);
		if (!secondTouch) {
			return jc->touch_state.t0Id;
		}
		else {
			return jc->touch_state.t1Id;
		}
	}
	return false;
}
bool JslGetTouchDown(int deviceId, bool secondTouch)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		std::shared_lock<std::shared_timed_mutex> stateLock(jc->state_lock);
		if (!secondTouch) {
			return jc->touch_state.t0Down;
		}
		else {
			return jc->touch_state.t1Down;
		}
	}
	return false;
}

float JslGetTouchX(int deviceId, bool secondTouch)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		std::shared_lock<std::shared_timed_mutex> stateLock(jc->state_lock);
		if (!secondTouch) {
			return jc->touch_state.t0X;
		}
		else {
			return jc->touch_state.t1X;
		}
	}
	return 0.0f;
}
float JslGetTouchY(int deviceId, bool secondTouch)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		std::shared_lock<std::shared_timed_mutex> stateLock(jc->state_lock);
		if (!secondTouch) {
			return jc->touch_state.t0Y;
		}
		else {
			return jc->touch_state.t1Y;
		}
	}
	return 0.0f;
}

// analog parameters have different resolutions depending on device
float JslGetStickStep(int deviceId)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		if (jc->controller_type != ControllerType::n_switch) {
			return 1.0f / 128.0;
		}
		else {
			std::lock_guard<std::mutex> calibrationLock(jc->modifying_lock);
			const uint16_t* Calibration = jc->left_right == 2 ? jc->stick_cal_x_r : jc->stick_cal_x_l;
			const uint16_t Range = Calibration[2] > Calibration[1]
				? (uint16_t)(Calibration[2] - Calibration[1]) : 0;
			return Range > 0 ? 1.0f / (float)Range : 1.0f / 2048.0f;
		}
	}
	return 0.0f;
}
float JslGetTriggerStep(int deviceId)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		return jc->controller_type != ControllerType::n_switch ? 1 / 256.0f : 1.0f;
	}
	return 1.0f;
}
float JslGetPollRate(int deviceId)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		return jc->controller_type != ControllerType::n_switch ? 250.0f : 66.6667f;
	}
	return 0.0f;
}
float JslGetTimeSinceLastUpdate(int deviceId)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		std::shared_lock<std::shared_timed_mutex> stateLock(jc->state_lock);
		auto time_now = std::chrono::steady_clock::now();
		return (float)(std::chrono::duration_cast<std::chrono::microseconds>(time_now - jc->last_polled).count() / 1000000.0);
	}
	return 0.0f;
}

// calibration
void JslResetContinuousCalibration(int deviceId) {
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		jc->reset_continuous_calibration();
	}
}
void JslStartContinuousCalibration(int deviceId) {
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		std::unique_lock<std::shared_timed_mutex> stateLock(jc->state_lock);
		jc->use_continuous_calibration = true;
		jc->cue_motion_reset = true;
	}
}
void JslPauseContinuousCalibration(int deviceId) {
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		std::unique_lock<std::shared_timed_mutex> stateLock(jc->state_lock);
		jc->use_continuous_calibration = false;
	}
}
void JslSetAutomaticCalibration(int deviceId, bool enabled) {
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		jc->modifying_lock.lock();
		jc->motion.SetCalibrationMode(enabled ? GamepadMotionHelpers::CalibrationMode::SensorFusion | GamepadMotionHelpers::CalibrationMode::Stillness : GamepadMotionHelpers::CalibrationMode::Manual);
		jc->modifying_lock.unlock();
	}
}
void JslGetCalibrationOffset(int deviceId, float& xOffset, float& yOffset, float& zOffset) {
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		// not technically modifying, but also not a simple getter
		jc->modifying_lock.lock();
		jc->motion.GetCalibrationOffset(xOffset, yOffset, zOffset);
		jc->modifying_lock.unlock();
	}
}
void JslSetCalibrationOffset(int deviceId, float xOffset, float yOffset, float zOffset) {
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		jc->modifying_lock.lock();
		jc->motion.SetCalibrationOffset(xOffset, yOffset, zOffset, 1);
		jc->modifying_lock.unlock();
	}
}
JSL_AUTO_CALIBRATION JslGetAutoCalibrationStatus(int deviceId) {
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		std::lock_guard<std::mutex> motionLock(jc->modifying_lock);
		JSL_AUTO_CALIBRATION calibration;

		calibration.autoCalibrationEnabled = jc->motion.GetCalibrationMode() != GamepadMotionHelpers::CalibrationMode::Manual;
		calibration.confidence = jc->motion.GetAutoCalibrationConfidence();
		calibration.isSteady = jc->motion.GetAutoCalibrationIsSteady();

		return calibration;
	}

	return {};
}

// this function will get called for each input event from each controller
void JslSetCallback(void(*callback)(int, JOY_SHOCK_STATE, JOY_SHOCK_STATE, IMU_STATE, IMU_STATE, float)) {
	// exclusive lock
	_callbackLock.lock();
	_pollCallback = callback;
	_callbackLock.unlock();
}

// this function will get called for each input event, even if touch data didn't update
void JslSetTouchCallback(void(*callback)(int, TOUCH_STATE, TOUCH_STATE, float)) {
	_callbackLock.lock();
	_pollTouchCallback = callback;
	_callbackLock.unlock();
}

// this function will get called for each device when it is newly connected
void JslSetConnectCallback(void(*callback)(int)) {
	// exclusive lock
	_callbackLock.lock();
	_connectCallback = callback;
	_callbackLock.unlock();
}

// this function will get called for each device when it is disconnected (and whether it was a timeout (true))
void JslSetDisconnectCallback(void(*callback)(int, bool)) {
	// exclusive lock
	_callbackLock.lock();
	_disconnectCallback = callback;
	_callbackLock.unlock();
}

// super-getter for reading a whole lot of state at once
JSL_SETTINGS JslGetControllerInfoAndSettings(int deviceId)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		std::shared_lock<std::shared_timed_mutex> stateLock(jc->state_lock);
		std::lock_guard<std::mutex> motionLock(jc->modifying_lock);
		JSL_SETTINGS settings;

		settings.gyroSpace = jc->gyroSpace;
		settings.playerNumber = jc->player_number;
		settings.splitType = jc->left_right;
		settings.isConnected = true;
		settings.isCalibrating = jc->use_continuous_calibration;
		settings.autoCalibrationEnabled = jc->motion.GetCalibrationMode() != GamepadMotionHelpers::CalibrationMode::Manual;

		switch (jc->controller_type)
		{
		case ControllerType::s_ds4:
			settings.controllerType = JS_TYPE_DS4;
			break;
		case ControllerType::s_ds:
			settings.controllerType = JS_TYPE_DS;
			break;
		default:
		case ControllerType::n_switch:
			settings.controllerType = jc->left_right;
			settings.colour = jc->body_colour;
			break;
		}

		if (jc->controller_type != ControllerType::n_switch)
		{
			// get led colour
			settings.colour = (int)(jc->led_b) | ((int)(jc->led_g) << 8) | ((int)(jc->led_r) << 16);
		}

		return settings;
	}
	return {};
}

// what split type of controller is this?
int JslGetControllerType(int deviceId)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		switch (jc->controller_type)
		{
		case ControllerType::s_ds4:
			return JS_TYPE_DS4;
		case ControllerType::s_ds:
			return JS_TYPE_DS;
		default:
		case ControllerType::n_switch:
			return jc->left_right;
		}
	}
	return 0;
}
// what split type of controller is this?
int JslGetControllerSplitType(int deviceId)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		return jc->left_right;
	}
	return 0;
}
// what colour is the controller (not all controllers support this; those that don't will report white)
int JslGetControllerColour(int deviceId)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	// this just reports body colour. Switch controllers also give buttons colour, and in Pro's case, left and right grips
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr) {
		return jc->body_colour;
	}
	return 0xFFFFFF;
}
// set controller light colour (not all controllers have a light whose colour can be set, but that just means nothing will be done when this is called -- no harm)
void JslSetLightColour(int deviceId, int colour)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr && jc->controller_type == ControllerType::s_ds4) {
		jc->modifying_lock.lock();
		jc->led_r = (colour >> 16) & 0xff;
		jc->led_g = (colour >> 8) & 0xff;
		jc->led_b = colour & 0xff;
		jc->set_ds4_rumble_light(
			jc->small_rumble,
			jc->big_rumble,
			jc->led_r,
			jc->led_g,
			jc->led_b);
		jc->modifying_lock.unlock();
	}
	else if(jc != nullptr && jc->controller_type == ControllerType::s_ds) {
		jc->modifying_lock.lock();
        jc->led_r = (colour >> 16) & 0xff;
        jc->led_g = (colour >> 8) & 0xff;
        jc->led_b = colour & 0xff;
        jc->set_ds5_rumble_light(
                jc->small_rumble,
                jc->big_rumble,
                jc->led_r,
                jc->led_g,
                jc->led_b,
                jc->player_number);
		jc->modifying_lock.unlock();
	}
}
// set controller rumble
void JslSetRumble(int deviceId, int smallRumble, int bigRumble)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr && jc->controller_type == ControllerType::s_ds4) {
		jc->modifying_lock.lock();
		jc->small_rumble = smallRumble;
		jc->big_rumble = bigRumble;
		jc->set_ds4_rumble_light(
			jc->small_rumble,
			jc->big_rumble,
			jc->led_r,
			jc->led_g,
			jc->led_b);
		jc->modifying_lock.unlock();
	}
    else if (jc != nullptr && jc->controller_type == ControllerType::s_ds) {
		jc->modifying_lock.lock();
        jc->small_rumble = smallRumble;
        jc->big_rumble = bigRumble;
        jc->set_ds5_rumble_light(
                jc->small_rumble,
                jc->big_rumble,
                jc->led_r,
                jc->led_g,
                jc->led_b,
                jc->player_number);
		jc->modifying_lock.unlock();
    }
}
// set controller player number indicator (not all controllers have a number indicator which can be set, but that just means nothing will be done when this is called -- no harm)
void JslSetPlayerNumber(int deviceId, int number)
{
	std::shared_lock<std::shared_timed_mutex> lock(_connectedLock);
	JoyShock* jc = GetJoyShockFromHandle(deviceId);
	if (jc != nullptr && jc->controller_type == ControllerType::n_switch) {
		jc->modifying_lock.lock();
		jc->player_number = number;
		unsigned char buf[64];
		memset(buf, 0x00, 0x40);
		buf[0] = (unsigned char)number;
		jc->send_subcommand(0x01, 0x30, buf, 1);
		jc->modifying_lock.unlock();
	}
	else if(jc != nullptr && jc->controller_type == ControllerType::s_ds) {
		jc->modifying_lock.lock();
	    jc->player_number = number;
        jc->set_ds5_rumble_light(
                jc->small_rumble,
                jc->big_rumble,
                jc->led_r,
                jc->led_g,
                jc->led_b,
                jc->player_number);
		jc->modifying_lock.unlock();
	}
}
