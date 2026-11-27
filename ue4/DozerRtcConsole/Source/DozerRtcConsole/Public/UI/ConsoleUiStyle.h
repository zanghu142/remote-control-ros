// Copyright (c) 2026.
// UMG 界面公共样式与小工具：颜色、中文字体、按代码构造 UWidget 的工厂函数。
// 所有控件都是标准 UMG 组件（UBorder/UTextBlock/UButton/UImage...），
// 因此可以由蓝图子类覆盖布局、替换素材与配色。
#pragma once

#include "CoreMinimal.h"
#include "Components/Border.h"
#include "Components/Button.h"
#include "Components/Image.h"
#include "Components/Overlay.h"
#include "Components/OverlaySlot.h"
#include "Components/ProgressBar.h"
#include "Components/TextBlock.h"
#include "Blueprint/WidgetTree.h"

namespace ConsoleUi
{
	// ---- 配色，取自 console_ui.h ----
	inline FLinearColor Background() { return FLinearColor(0.045f, 0.063f, 0.086f, 1.0f); }
	inline FLinearColor Surface() { return FLinearColor(0.075f, 0.098f, 0.125f, 1.0f); }
	inline FLinearColor SurfaceAlt() { return FLinearColor(0.078f, 0.106f, 0.137f, 1.0f); }
	inline FLinearColor CardBackground() { return FLinearColor(20.f / 255.f, 27.f / 255.f, 35.f / 255.f, 1.0f); }
	inline FLinearColor BorderColor() { return FLinearColor(0.19f, 0.25f, 0.31f, 0.65f); }
	inline FLinearColor BorderSoft() { return FLinearColor(0.19f, 0.25f, 0.31f, 0.45f); }
	inline FLinearColor Text() { return FLinearColor(0.89f, 0.93f, 0.96f, 1.0f); }
	inline FLinearColor Muted() { return FLinearColor(0.53f, 0.60f, 0.67f, 1.0f); }
	inline FLinearColor Accent() { return FLinearColor(0.24f, 0.78f, 0.68f, 1.0f); }
	inline FLinearColor Warning() { return FLinearColor(0.96f, 0.72f, 0.38f, 1.0f); }
	inline FLinearColor Danger() { return FLinearColor(0.95f, 0.35f, 0.35f, 1.0f); }
	inline FLinearColor Ok() { return FLinearColor(0.35f, 0.80f, 0.50f, 1.0f); }
	inline FLinearColor HeaderActive() { return FLinearColor(0.10f, 0.25f, 0.24f, 1.0f); }
	inline FLinearColor ButtonIdle() { return FLinearColor(0.13f, 0.18f, 0.22f, 1.0f); }
	inline FLinearColor ButtonPrimary() { return FLinearColor(0.10f, 0.39f, 0.34f, 1.0f); }

	// Slate 默认字体没有 CJK 字形，这里按原程序的做法在常见路径找中文字体。
	inline FSlateFontInfo ConsoleFont(int32 Size)
	{
		static bool bSearched = false;
		static TSharedPtr<FCompositeFont> Found;
		if (!bSearched)
		{
			bSearched = true;
			const TCHAR* Candidates[] = {
				TEXT("C:/Windows/Fonts/msyh.ttc"),
				TEXT("C:/Windows/Fonts/msyhl.ttc"),
				TEXT("C:/Windows/Fonts/simhei.ttf"),
				TEXT("C:/Windows/Fonts/simsun.ttc"),
				TEXT("/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc"),
				TEXT("/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc"),
				TEXT("/usr/share/fonts/truetype/wqy/wqy-microhei.ttc")
			};
			for (const TCHAR* Candidate : Candidates)
			{
				if (!FPaths::FileExists(Candidate))
				{
					continue;
				}
				TSharedPtr<FCompositeFont> Font = MakeShared<FCompositeFont>();
				FTypefaceEntry& Entry = Font->DefaultTypeface.Fonts.AddDefaulted_GetRef();
				Entry.Name = TEXT("Regular");
				Entry.Font = FFontData(FString(Candidate), EFontHinting::Default, EFontLoadingPolicy::LazyLoad);
				Found = Font;
				break;
			}
		}
		if (Found.IsValid())
		{
			return FSlateFontInfo(Found, Size);
		}
		return FCoreStyle::GetDefaultFontStyle(TEXT("Regular"), Size);
	}

	// UOverlaySlot 的默认对齐是 HAlign_Left / VAlign_Top（不是 Fill），
	// 直接 AddChildToOverlay 会让子控件缩在左上角、彼此重叠。
	// 这里统一改成双向填满，铺满父级 Overlay。
	inline UOverlaySlot* AddOverlayFill(UOverlay* Overlay, UWidget* Child,
		const FMargin& Padding = FMargin(0.0f))
	{
		if (Overlay == nullptr || Child == nullptr)
		{
			return nullptr;
		}
		UOverlaySlot* ChildSlot = Overlay->AddChildToOverlay(Child);
		if (ChildSlot != nullptr)
		{
			ChildSlot->SetHorizontalAlignment(HAlign_Fill);
			ChildSlot->SetVerticalAlignment(VAlign_Fill);
			ChildSlot->SetPadding(Padding);
		}
		return ChildSlot;
	}

	// ---- 工厂 ----
	inline UTextBlock* MakeText(UWidgetTree* Tree, const FString& InText, int32 Size,
		const FLinearColor& Color, bool bBold = false)
	{
		UTextBlock* Block = Tree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass());
		Block->SetText(FText::FromString(InText));
		Block->SetFont(ConsoleFont(Size));
		Block->SetColorAndOpacity(FSlateColor(Color));
		return Block;
	}

	inline UBorder* MakePanel(UWidgetTree* Tree, const FLinearColor& Color,
		const FMargin& Padding = FMargin(0.0f))
	{
		UBorder* Panel = Tree->ConstructWidget<UBorder>(UBorder::StaticClass());
		Panel->SetBrushColor(Color);
		Panel->SetPadding(Padding);
		return Panel;
	}

	inline UButton* MakeButton(UWidgetTree* Tree, const FString& Label, const FLinearColor& Bg,
		UTextBlock** OutLabel = nullptr, int32 FontSize = 12)
	{
		UButton* Button = Tree->ConstructWidget<UButton>(UButton::StaticClass());
		Button->SetBackgroundColor(Bg);
		UTextBlock* LabelWidget = MakeText(Tree, Label, FontSize, ConsoleUi::Text());
		LabelWidget->SetJustification(ETextJustify::Center);
		Button->AddChild(LabelWidget);
		if (OutLabel != nullptr)
		{
			*OutLabel = LabelWidget;
		}
		return Button;
	}

	inline UProgressBar* MakeBar(UWidgetTree* Tree, const FLinearColor& Fill)
	{
		UProgressBar* Bar = Tree->ConstructWidget<UProgressBar>(UProgressBar::StaticClass());
		Bar->SetPercent(0.0f);
		Bar->SetFillColorAndOpacity(Fill);
		return Bar;
	}

	inline UTextBlock* Label(UWidgetTree* Tree, UTextBlock* Block, const FString& InText,
		const FLinearColor& Color)
	{
		Block->SetText(FText::FromString(InText));
		Block->SetColorAndOpacity(FSlateColor(Color));
		return Block;
	}
} // namespace ConsoleUi
