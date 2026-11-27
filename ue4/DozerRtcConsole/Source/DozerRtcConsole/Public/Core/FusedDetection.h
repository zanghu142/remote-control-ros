// Copyright (c) 2026. Ported from
// src/remote_drive/protocols/fused_detection.proto 与
// src/remote_drive/dozer_rtc_console/src/app/fused_detection_view.h
//
// 手写 proto3 解析器（只解析 console 需要的字段，未知字段按 wire type 跳过），
// 以及按相机缓存、接收后 500ms 过期的快照视图。
#pragma once

#include "Core/ConsoleTypes.h"

#include <chrono>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace dozer
{
namespace console
{

bool DecodeFusedSnapshot(const uint8_t* Data, std::size_t Size, FFusedSnapshot& Out);
// 供模拟端与自测使用：proto3 语义，零值字段省略。
std::vector<uint8_t> EncodeFusedSnapshot(const FFusedSnapshot& Snapshot);

class FFusedDetectionView
{
public:
	using FClock = std::chrono::steady_clock;
	using FSnapshotPtr = std::shared_ptr<const FFusedSnapshot>;

	// 返回 true 表示快照被接受（非空、可解析、序号更新）。
	bool Update(const uint8_t* Data, std::size_t Size, FClock::time_point ReceivedAt);
	// 按设备/相机缓存，返回所有未过期的叠框快照。
	void GetOverlays(FClock::time_point Now, std::vector<FSnapshotPtr>& Out) const;
	FSnapshotPtr GetFull(FClock::time_point Now) const;
	void Clear();
	bool IsEmpty() const { return !Full.Snapshot && Cameras.empty(); }

private:
	struct FTimedSnapshot
	{
		FSnapshotPtr Snapshot;
		FClock::time_point ReceivedAt{};

		FSnapshotPtr Get(FClock::time_point Now) const;
	};

	FTimedSnapshot Full;
	std::map<std::string, FTimedSnapshot> Cameras;
};

} // namespace console
} // namespace dozer
