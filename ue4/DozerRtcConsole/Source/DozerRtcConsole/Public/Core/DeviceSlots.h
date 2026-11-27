// Copyright (c) 2026. Ported from
// src/remote_drive/dozer_rtc_console/src/app/device_slot_registry.h
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <string>

namespace dozer
{
namespace console
{

struct FDeviceSlot
{
	std::string DeviceId;
	uint32_t SessionId = 0;
	bool bConflict = false;
};

// 把 device.identity.v1 上报的设备名映射到 4 个固定画面槽位。
// 同一设备名出现两个会话时标记冲突并清空槽位，避免误接管。
class FDeviceSlotRegistry
{
public:
	void Configure(const std::array<std::string, 4>& InBindings) { Bindings = InBindings; }

	void Identify(uint32_t SessionId, const std::string& DeviceId) { Identities[SessionId] = DeviceId; }
	void Disconnect(uint32_t SessionId) { Identities.erase(SessionId); }
	void Clear() { Identities.clear(); }

	std::string Label(uint32_t SessionId) const
	{
		const auto Found = Identities.find(SessionId);
		return Found == Identities.end() ? "session " + std::to_string(SessionId) : Found->second;
	}

	std::array<FDeviceSlot, 4> Snapshot() const
	{
		std::array<FDeviceSlot, 4> Slots;
		for (std::size_t Index = 0; Index < Slots.size(); ++Index)
		{
			Slots[Index].DeviceId = Bindings[Index];
			if (Bindings[Index].empty())
			{
				continue;
			}
			for (const auto& Identity : Identities)
			{
				if (Identity.second != Bindings[Index])
				{
					continue;
				}
				if (Slots[Index].SessionId != 0)
				{
					Slots[Index].bConflict = true;
				}
				Slots[Index].SessionId = Identity.first;
			}
			if (Slots[Index].bConflict)
			{
				Slots[Index].SessionId = 0;
			}
		}
		return Slots;
	}

	const std::array<std::string, 4>& GetBindings() const { return Bindings; }

private:
	std::array<std::string, 4> Bindings;
	std::map<uint32_t, std::string> Identities;
};

} // namespace console
} // namespace dozer
