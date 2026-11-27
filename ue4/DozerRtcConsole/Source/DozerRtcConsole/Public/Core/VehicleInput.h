// Copyright (c) 2026. Ported from
// src/remote_drive/dozer_rtc_console/src/app/vehicle_control_sender.h/.cpp
//
// 输入 -> 驾驶指令的映射、方向盘角度积分、手柄机器狗动作边沿状态、
// 以及“哪些 peer 可以作为控制目标”的注册表。全部为纯 C++。
#pragma once

#include "Core/ConsoleTypes.h"

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <vector>

namespace dozer
{
namespace console
{

struct FVehicleControlInput
{
	bool bForward = false;
	bool bReverse = false;
	bool bLeft = false;
	bool bRight = false;
	bool bEmergencyStop = false;
	float Throttle = 0.0f;
};

float ClampVehicleThrottle(float Throttle);
// 原实现：按住方向键时角度按 360°/s 积分，并 clamp 到 ±wheel_range/2。
double UpdateSteeringAngle(double Angle, bool bLeft, bool bRight,
	double ElapsedSeconds, double WheelRangeDeg);
FDriveCommand MakeVehicleDriveCommand(const FVehicleControlInput& Input);

constexpr float kVehicleThrottleStep = 0.05f;

// ---------------------------------------------------------------------------
// 手柄机器狗动作：仅在发送成功后推进边沿状态；横移需要周期心跳。
// ---------------------------------------------------------------------------
class FGamepadDogActionState
{
public:
	using FSendCallback = std::function<bool(EDogActionType, float, bool)>;

	explicit FGamepadDogActionState(uint64_t LateralHeartbeatMs = 100);

	void Update(bool bDpadLeft, bool bDpadRight, bool bStand, bool bLieDown,
		float Speed, uint64_t NowMs, const FSendCallback& Send);
	// 手柄断开时重复调用，直到横移停止成功发送。
	bool StopForDisconnect(const FSendCallback& Send);
	void Reset();

	bool IsLateralActive() const { return Lateral != 0; }

private:
	uint64_t LateralHeartbeatMs = 100;
	int32_t Lateral = 0;
	uint64_t LastLateralSentMs = 0;
	bool bStandSent = false;
	bool bLieDownSent = false;
};

// ---------------------------------------------------------------------------
// 控制目标注册表：对端 P2P 已连接且 vehicle.control.v1 通道已打开才可选。
// ---------------------------------------------------------------------------
class FVehicleControlTargetRegistry
{
public:
	void Clear();
	// 断开的会话正是当前选择目标时返回 true（调用方据此停止控制）。
	bool SetP2PConnected(uint32_t SessionId, bool bConnected);
	void SetControlChannelOpen(uint32_t SessionId, bool bOpen);
	std::vector<uint32_t> AvailableTargets() const;
	bool SelectTarget(uint32_t SessionId);
	uint32_t SelectedTarget() const;
	bool IsSelectedTargetReady() const;

private:
	struct FPeerState
	{
		bool bConnected = false;
		bool bControlChannelOpen = false;
	};

	mutable std::mutex Mutex;
	std::map<uint32_t, FPeerState> Peers;
	uint32_t SelectedTargetId = 0;
};

} // namespace console
} // namespace dozer
