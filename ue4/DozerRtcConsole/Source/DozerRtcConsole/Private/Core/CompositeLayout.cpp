// Copyright (c) 2026. Ported from src/remote_drive/dozer_rtc_console/src/app/video_composite_layout.cpp
// and video_detection_overlay.cpp
#include "Core/CompositeLayout.h"

#include <algorithm>
#include <cmath>

namespace dozer
{
namespace console
{
namespace
{

constexpr float kTileGap = 4.0f;
constexpr float kPictureInPictureInset = 8.0f;
constexpr float kPictureInPictureWidthRatio = 0.28f;
constexpr float kPictureInPictureHeightRatio = 0.30f;
constexpr float kPictureInPictureMaxWidth = 384.0f;
constexpr float kSurroundGridAspect = 16.0f / 9.0f;

FVideoTilePlacement MakePlacement(EVideoTileId Tile, const FVideoRect& Rect, bool bPictureInPicture)
{
	FVideoTilePlacement Placement;
	Placement.Tile = Tile;
	Placement.Rect = Rect;
	Placement.bPictureInPicture = bPictureInPicture;
	return Placement;
}

FVideoRect FitBottomRight(float CanvasWidth, float CanvasHeight, float Aspect)
{
	const float InsetX = std::min(kPictureInPictureInset, std::max(0.0f, (CanvasWidth - 1.0f) * 0.5f));
	const float InsetY = std::min(kPictureInPictureInset, std::max(0.0f, (CanvasHeight - 1.0f) * 0.5f));
	const float MaxWidth = std::max(1.0f, std::min(CanvasWidth - InsetX,
		std::min(kPictureInPictureMaxWidth, CanvasWidth * kPictureInPictureWidthRatio)));
	const float MaxHeight = std::max(1.0f, std::min(CanvasHeight - InsetY,
		CanvasHeight * kPictureInPictureHeightRatio));
	const float SafeAspect = Aspect > 0.0f ? Aspect : 1.0f;

	float Width = MaxWidth;
	float Height = Width / SafeAspect;
	if (Height > MaxHeight)
	{
		Height = MaxHeight;
		Width = Height * SafeAspect;
	}

	FVideoRect Rect;
	Rect.X = std::max(0.0f, CanvasWidth - InsetX - Width);
	Rect.Y = std::max(0.0f, CanvasHeight - InsetY - Height);
	Rect.Width = std::max(1.0f, Width);
	Rect.Height = std::max(1.0f, Height);
	return Rect;
}

void AppendGrid(const FVideoRect& Bounds, bool bPictureInPicture,
	std::vector<FVideoTilePlacement>& Placements)
{
	const float GapX = std::min(kTileGap, std::max(0.0f, (Bounds.Width - 1.0f) * 0.5f));
	const float GapY = std::min(kTileGap, std::max(0.0f, (Bounds.Height - 1.0f) * 0.5f));
	const float CellWidth = std::max(0.5f, (Bounds.Width - GapX) * 0.5f);
	const float CellHeight = std::max(0.5f, (Bounds.Height - GapY) * 0.5f);

	const FVideoRect Front{Bounds.X, Bounds.Y, CellWidth, CellHeight};
	const FVideoRect Rear{Bounds.X + CellWidth + GapX, Bounds.Y, CellWidth, CellHeight};
	const FVideoRect Left{Bounds.X, Bounds.Y + CellHeight + GapY, CellWidth, CellHeight};
	const FVideoRect Right{Bounds.X + CellWidth + GapX, Bounds.Y + CellHeight + GapY, CellWidth, CellHeight};
	Placements.push_back(MakePlacement(EVideoTileId::SurroundFront, Front, bPictureInPicture));
	Placements.push_back(MakePlacement(EVideoTileId::SurroundRear, Rear, bPictureInPicture));
	Placements.push_back(MakePlacement(EVideoTileId::SurroundLeft, Left, bPictureInPicture));
	Placements.push_back(MakePlacement(EVideoTileId::SurroundRight, Right, bPictureInPicture));
}

bool IsValidRect(const FNormalizedRect& Rect)
{
	return std::isfinite(Rect.Left) && std::isfinite(Rect.Top) && std::isfinite(Rect.Right) &&
		std::isfinite(Rect.Bottom) && Rect.Right > Rect.Left && Rect.Bottom > Rect.Top;
}

} // anonymous namespace

FVideoCompositeLayout ComputeVideoCompositeLayout(bool bBinocularMode, float CanvasWidth,
	float CanvasHeight, float StereoAspect)
{
	const float Width = std::max(1.0f, CanvasWidth);
	const float Height = std::max(1.0f, CanvasHeight);
	FVideoCompositeLayout Layout;
	(void)StereoAspect;

	if (bBinocularMode)
	{
		Layout.Placements.push_back(
			MakePlacement(EVideoTileId::Stereo, FVideoRect{0.0f, 0.0f, Width, Height}, false));
		Layout.PictureInPictureBounds = FitBottomRight(Width, Height, kSurroundGridAspect);
		AppendGrid(Layout.PictureInPictureBounds, true, Layout.Placements);
		return Layout;
	}

	AppendGrid(FVideoRect{0.0f, 0.0f, Width, Height}, false, Layout.Placements);
	Layout.PictureInPictureBounds = FVideoRect{0.0f, 0.0f, 0.0f, 0.0f};
	return Layout;
}

bool MapDetectionRectToImage(const FNormalizedRect& SourceRect, const FNormalizedRect& SourceCrop,
	const FVideoRect& Image, FVideoRect& OutMapped)
{
	if (!IsValidRect(SourceRect) || !IsValidRect(SourceCrop) || SourceCrop.Left < 0.0f ||
		SourceCrop.Top < 0.0f || SourceCrop.Right > 1.0f || SourceCrop.Bottom > 1.0f ||
		!std::isfinite(Image.X) || !std::isfinite(Image.Y) || !std::isfinite(Image.Width) ||
		!std::isfinite(Image.Height) || Image.Width <= 0.0f || Image.Height <= 0.0f)
	{
		return false;
	}

	const float Left = std::max(SourceRect.Left, SourceCrop.Left);
	const float Top = std::max(SourceRect.Top, SourceCrop.Top);
	const float Right = std::min(SourceRect.Right, SourceCrop.Right);
	const float Bottom = std::min(SourceRect.Bottom, SourceCrop.Bottom);
	if (Right <= Left || Bottom <= Top)
	{
		return false;
	}

	const float ScaleX = Image.Width / (SourceCrop.Right - SourceCrop.Left);
	const float ScaleY = Image.Height / (SourceCrop.Bottom - SourceCrop.Top);
	OutMapped.X = Image.X + (Left - SourceCrop.Left) * ScaleX;
	OutMapped.Y = Image.Y + (Top - SourceCrop.Top) * ScaleY;
	OutMapped.Width = (Right - Left) * ScaleX;
	OutMapped.Height = (Bottom - Top) * ScaleY;
	return true;
}

FVideoRect FitAspectInRect(const FVideoRect& Area, float SourceAspect)
{
	FVideoRect Result = Area;
	if (Area.Width <= 0.0f || Area.Height <= 0.0f)
	{
		return Result;
	}
	const float Aspect = SourceAspect > 0.0f ? SourceAspect : Area.Width / Area.Height;
	const float AreaAspect = Area.Width / Area.Height;
	if (AreaAspect > Aspect)
	{
		Result.Width = Area.Height * Aspect;
		Result.Height = Area.Height;
		Result.X = Area.X + (Area.Width - Result.Width) * 0.5f;
	}
	else
	{
		Result.Width = Area.Width;
		Result.Height = Area.Width / Aspect;
		Result.Y = Area.Y + (Area.Height - Result.Height) * 0.5f;
	}
	return Result;
}

} // namespace console
} // namespace dozer
