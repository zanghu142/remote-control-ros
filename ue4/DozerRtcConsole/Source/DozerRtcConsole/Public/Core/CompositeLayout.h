// Copyright (c) 2026. Ported from
// src/remote_drive/dozer_rtc_console/src/app/video_composite_layout.h/.cpp
// src/remote_drive/dozer_rtc_console/src/app/video_detection_overlay.h/.cpp
//
// 画面合成规则与检测框映射，纯几何计算，单位都是像素。
// 规则：双目模式 = 立体全屏 + 右下角 16:9 环视小窗（2x2 共 4 路）；
//       环视模式 = 画布铺满 2x2 共 4 路。
#pragma once

#include <vector>

namespace dozer
{
namespace console
{

enum class EVideoTileId
{
	Stereo,
	SurroundFront,
	SurroundRear,
	SurroundLeft,
	SurroundRight,
};

struct FVideoRect
{
	float X = 0.0f;
	float Y = 0.0f;
	float Width = 0.0f;
	float Height = 0.0f;
};

struct FVideoTilePlacement
{
	EVideoTileId Tile = EVideoTileId::Stereo;
	FVideoRect Rect;
	bool bPictureInPicture = false;
};

struct FVideoCompositeLayout
{
	std::vector<FVideoTilePlacement> Placements;
	FVideoRect PictureInPictureBounds;
};

FVideoCompositeLayout ComputeVideoCompositeLayout(bool bBinocularMode, float CanvasWidth,
	float CanvasHeight, float StereoAspect);

struct FNormalizedRect
{
	float Left = 0.0f;
	float Top = 0.0f;
	float Right = 0.0f;
	float Bottom = 0.0f;
};

// 检测坐标属于完整源帧；裁剪后映射到实际图像区域，不包含标题或黑边。
bool MapDetectionRectToImage(const FNormalizedRect& SourceRect, const FNormalizedRect& SourceCrop,
	const FVideoRect& Image, FVideoRect& OutMapped);

// 在给定区域内按源宽高比做等比适配（letterbox），返回实际画面矩形。
FVideoRect FitAspectInRect(const FVideoRect& Area, float SourceAspect);

} // namespace console
} // namespace dozer
