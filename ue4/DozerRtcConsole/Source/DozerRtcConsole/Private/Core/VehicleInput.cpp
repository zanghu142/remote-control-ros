// Copyright (c) 2026. Ported from src/remote_drive/dozer_rtc_console/src/app/vehicle_control_sender.cpp
#include "Core/VehicleInput.h"

#include <algorithm>
#include <cmath>

namespace dozer
{
namespace console
{

double UpdateSteeringAngle(double Angle, bool bLeft, bool bRight,
	double ElapsedSeconds, double WheelRangeDeg)
{
	if (!std::isfinite(WheelRangeDeg) || WheelRangeDeg <= 0.0)
	{
		return 0.0;
	}
	if (!std::isfinite(Angle))
	{
		Angle = 0.0;
	}
	const double Limit = WheelRangeDeg * 0.5;
	if (bLeft != bRight && std::isfinite(ElapsedSeconds) && ElapsedSeconds > 0.0)
	{
		Angle += (bRight ? 1.0 : -1.0) * 360.0 * std::min(ElapsedSeconds, 0.1);
	}
	return std::max(-Limit, std::min(Limit, Angle));
}

float ClampVehicleThrottle(float Throttle)
{
	if (!std::isfinite(Throttle))
	{
		return 0.0f;
	}
	return std::max(0.0f, std::min(1.0f, Throttle));
}

FDriveCommand MakeVehicleDriveCommand(const FVehicleControlInput& Input)
{
	FDriveCommand Command;
	if (Input.bEmergencyStop)
	{
		Command.DriveDirection = EDriveDirection::Stop;
		Command.SteeringDirection = ESteeringDirection::Center;
		Command.Throttle = 0.0f;
		Command.Brake = 1.0f;
		return Command;
	}

	if (Input.bForward && !Input.bReverse)
	{
		Command.DriveDirection = EDriveDirection::Forward;
	}
	else if (Input.bReverse && !Input.bForward)
	{
		Command.DriveDirection = EDriveDirection::Reverse;
	}
	else
	{
		Command.DriveDirection = EDriveDirection::Stop;
	}

	if (Input.bLeft && !Input.bRight)
	{
		Command.SteeringDirection = ESteeringDirection::Left;
	}
	else if (Input.bRight && !Input.bLeft)
	{
		Command.SteeringDirection = ESteeringDirection::Right;
	}
	else
	{
		Command.SteeringDirection = ESteeringDirection::Center;
	}

	Command.Throttle = ClampVehicleThrottle(Input.Throttle);
	Command.Brake = 0.0f;
	return Command;
}

// ---------------------------------------------------------------------------
// FGamepadDogActionState
// ---------------------------------------------------------------------------
FGamepadDogActionState::FGamepadDogActionState(uint64_t LateralHeartbeatMsIn)
	: LateralHeartbeatMs(LateralHeartbeatMsIn == 0 ? 100 : LateralHeartbeatMsIn)
{
}

void FGamepadDogActionState::Update(bool bDpadLeft, bool bDpadRight, bool bStand,
	bool bLieDown, float Speed, uint64_t NowMs, const FSendCallback& Send)
{
	if (!Send)
	{
		return;
	}

	const int32_t DesiredLateral = bDpadLeft == bDpadRight ? 0 : (bDpadLeft ? -1 : 1);
	const bool bLateralChanged = DesiredLateral != Lateral;
	const bool bHeartbeatDue = DesiredLateral != 0 && NowMs >= LastLateralSentMs &&
		NowMs - LastLateralSentMs >= LateralHeartbeatMs;
	if (bLateralChanged || bHeartbeatDue)
	{
		EDogActionType Action = EDogActionType::LateralStop;
		if (DesiredLateral < 0)
		{
			Action = EDogActionType::LateralLeft;
		}
		else if (DesiredLateral > 0)
		{
			Action = EDogActionType::LateralRight;
		}
		if (Send(Action, Speed, bLateralChanged))
		{
			Lateral = DesiredLateral;
			LastLateralSentMs = NowMs;
		}
	}

	if (!bStand)
	{
		bStandSent = false;
	}
	else if (!bStandSent && Send(EDogActionType::Stand, 0.0f, true))
	{
		bStandSent = true;
	}
	if (!bLieDown)
	{
		bLieDownSent = false;
	}
	else if (!bLieDownSent && Send(EDogActionType::LieDown, 0.0f, true))
	{
		bLieDownSent = true;
	}
}

bool FGamepadDogActionState::StopForDisconnect(const FSendCallback& Send)
{
	bStandSent = false;
	bLieDownSent = false;
	if (Lateral == 0)
	{
		return true;
	}
	if (!Send || !Send(EDogActionType::LateralStop, 0.0f, true))
	{
		return false;
	}
	Lateral = 0;
	LastLateralSentMs = 0;
	return true;
}

void FGamepadDogActionState::Reset()
{
	bStandSent = false;
	bLieDownSent = false;
	Lateral = 0;
	LastLateralSentMs = 0;
}

// ---------------------------------------------------------------------------
// FVehicleControlTargetRegistry
// ---------------------------------------------------------------------------
void FVehicleControlTargetRegistry::Clear()
{
	std::lock_guard<std::mutex> Lock(Mutex);
	Peers.clear();
	SelectedTargetId = 0;
}

bool FVehicleControlTargetRegistry::SetP2PConnected(uint32_t SessionId, bool bConnected)
{
	if (SessionId == 0)
	{
		return false;
	}
	std::lock_guard<std::mutex> Lock(Mutex);
	FPeerState& Peer = Peers[SessionId];
	Peer.bConnected = bConnected;
	if (!bConnected)
	{
		Peer.bControlChannelOpen = false;
		const bool bSelectedDisconnected = SelectedTargetId == SessionId;
		if (bSelectedDisconnected)
		{
			SelectedTargetId = 0;
		}
		Peers.erase(SessionId);
		return bSelectedDisconnected;
	}
	return false;
}

void FVehicleControlTargetRegistry::SetControlChannelOpen(uint32_t SessionId, bool bOpen)
{
	if (SessionId == 0)
	{
		return;
	}
	std::lock_guard<std::mutex> Lock(Mutex);
	FPeerState& Peer = Peers[SessionId];
	Peer.bControlChannelOpen = bOpen;
}

std::vector<uint32_t> FVehicleControlTargetRegistry::AvailableTargets() const
{
	std::vector<uint32_t> Targets;
	std::lock_guard<std::mutex> Lock(Mutex);
	for (const auto& Entry : Peers)
	{
		if (Entry.second.bConnected && Entry.second.bControlChannelOpen)
		{
			Targets.push_back(Entry.first);
		}
	}
	return Targets;
}

bool FVehicleControlTargetRegistry::SelectTarget(uint32_t SessionId)
{
	std::lock_guard<std::mutex> Lock(Mutex);
	if (SessionId == 0)
	{
		SelectedTargetId = 0;
		return true;
	}
	const auto It = Peers.find(SessionId);
	if (It == Peers.end() || !It->second.bConnected || !It->second.bControlChannelOpen)
	{
		return false;
	}
	SelectedTargetId = SessionId;
	return true;
}

uint32_t FVehicleControlTargetRegistry::SelectedTarget() const
{
	std::lock_guard<std::mutex> Lock(Mutex);
	return SelectedTargetId;
}

bool FVehicleControlTargetRegistry::IsSelectedTargetReady() const
{
	std::lock_guard<std::mutex> Lock(Mutex);
	const auto It = Peers.find(SelectedTargetId);
	return SelectedTargetId != 0 && It != Peers.end() && It->second.bConnected &&
		It->second.bControlChannelOpen;
}

} // namespace console
} // namespace dozer
