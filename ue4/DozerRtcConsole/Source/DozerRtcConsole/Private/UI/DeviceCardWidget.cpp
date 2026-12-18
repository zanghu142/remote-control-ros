// Copyright (c) 2026.
#include "UI/DeviceCardWidget.h"

#include "Blueprint/WidgetTree.h"
#include "Components/Border.h"
#include "Components/PanelWidget.h"
#include "Components/Button.h"
#include "Components/CanvasPanel.h"
#include "Components/CanvasPanelSlot.h"
#include "Components/HorizontalBox.h"
#include "Components/HorizontalBoxSlot.h"
#include "Components/Image.h"
#include "Components/Overlay.h"
#include "Components/OverlaySlot.h"
#include "Components/SizeBox.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Components/VerticalBoxSlot.h"
#include "Core/CompositeLayout.h"
#include "UI/ConsoleUiStyle.h"
#include "UI/DetectionBoxWidget.h"
#include "DozerRtcConsole.h"

using namespace dozer::console;

namespace
{
	FLinearColor ColorForClass(int32 ClassId)
	{
		switch (ClassId)
		{
		case 1: return ConsoleUi::Warning();
		case 2: return ConsoleUi::Accent();
		case 3: return FLinearColor(0.45f, 0.62f, 0.95f, 1.0f);
		default: return ConsoleUi::Muted();
		}
	}

	const TCHAR* CameraForTile(dozer::console::EVideoTileId Tile)
	{
		using dozer::console::EVideoTileId;
		switch (Tile)
		{
		case EVideoTileId::SurroundFront: return TEXT("front");
		case EVideoTileId::SurroundRear: return TEXT("rear");
		case EVideoTileId::SurroundLeft: return TEXT("left");
		case EVideoTileId::SurroundRight: return TEXT("right");
		default: return TEXT("front");
		}
	}
}

TSharedRef<SWidget> UDeviceCardWidget::RebuildWidget()
{
	if (!bLayoutBuilt)
	{
		bLayoutBuilt = true;
		// 蓝图里已经画好卡片（绑定到 MainImage/VideoCanvas）时直接用蓝图的
		const bool bBlueprintCard = MainImage != nullptr && VideoCanvas != nullptr;
		if (!bBlueprintCard)
		{
			BuildDefaultTree();
		}
	}
	return Super::RebuildWidget();
}

void UDeviceCardWidget::BuildDefaultTree()
{
	if (!WidgetTree)
	{
		return;
	}

	UOverlay* Root = Cast<UOverlay>(WidgetTree->RootWidget);
	if (Root == nullptr)
	{
		UPanelWidget* Container = Cast<UPanelWidget>(WidgetTree->RootWidget);
		Root = WidgetTree->ConstructWidget<UOverlay>(UOverlay::StaticClass(), TEXT("CardRoot"));
		if (Container != nullptr && Container->GetChildrenCount() == 0)
		{
			Container->AddChild(Root);
			if (UCanvasPanelSlot* CanvasSlot = Cast<UCanvasPanelSlot>(Root->Slot))
			{
				CanvasSlot->SetAnchors(FAnchors(0.0f, 0.0f, 1.0f, 1.0f));
				CanvasSlot->SetOffsets(FMargin(0.0f));
			}
		}
		else
		{
			WidgetTree->RootWidget = Root;
		}
	}

	if (CardBackground == nullptr)
	{
		CardBackground = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass(), TEXT("CardBackground"));
		CardBackground->SetBrushColor(CardIdleColor);
		CardBackground->SetPadding(FMargin(0.0f));
		CardBackground->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
		ConsoleUi::AddOverlayFill(Root, CardBackground);
	}

	UVerticalBox* Column = WidgetTree->ConstructWidget<UVerticalBox>(UVerticalBox::StaticClass(), TEXT("CardColumn"));
	ConsoleUi::AddOverlayFill(Root, Column);

	// ---- 标题栏 ----
	USizeBox* HeaderBox = WidgetTree->ConstructWidget<USizeBox>(USizeBox::StaticClass(), TEXT("HeaderBox"));
	HeaderBox->SetHeightOverride(30.0f);
	UHorizontalBox* Header = WidgetTree->ConstructWidget<UHorizontalBox>(UHorizontalBox::StaticClass(), TEXT("CardHeader"));
	HeaderBox->AddChild(Header);
	if (UVerticalBoxSlot* HeaderSlot = Column->AddChildToVerticalBox(HeaderBox))
	{
		HeaderSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
		HeaderSlot->SetPadding(FMargin(10.0f, 2.0f, 6.0f, 0.0f));
	}

	auto AddHeaderItem = [Header](UWidget* Widget, float LeftPadding, bool bFill)
	{
		if (UHorizontalBoxSlot* ItemSlot = Header->AddChildToHorizontalBox(Widget))
		{
			ItemSlot->SetPadding(FMargin(LeftPadding, 0.0f, 0.0f, 0.0f));
			ItemSlot->SetVerticalAlignment(VAlign_Center);
			ItemSlot->SetSize(bFill ? FSlateChildSize(ESlateSizeRule::Fill) : FSlateChildSize(ESlateSizeRule::Automatic));
		}
	};

	if (SlotIndexText == nullptr)
	{
		SlotIndexText = ConsoleUi::MakeText(WidgetTree, TEXT("01"), 11, ConsoleUi::Muted());
	}
	AddHeaderItem(SlotIndexText, 0.0f, false);

	if (DeviceNameText == nullptr)
	{
		DeviceNameText = ConsoleUi::MakeText(WidgetTree, TEXT("-"), 12, ConsoleUi::Text());
	}
	AddHeaderItem(DeviceNameText, 8.0f, true);

	if (StatusText == nullptr)
	{
		StatusText = ConsoleUi::MakeText(WidgetTree, TEXT("设备离线"), 11, ConsoleUi::Muted());
		StatusText->SetJustification(ETextJustify::Right);
	}
	AddHeaderItem(StatusText, 8.0f, false);

	if (SelectButton == nullptr)
	{
		SelectButton = ConsoleUi::MakeButton(WidgetTree, TEXT("选择"), ConsoleUi::ButtonIdle(), nullptr, 11);
		SelectButton->OnClicked.AddDynamic(this, &UDeviceCardWidget::HandleSelectClicked);
	}
	AddHeaderItem(SelectButton, 8.0f, false);

	if (FullscreenButton == nullptr)
	{
		FullscreenButton = ConsoleUi::MakeButton(WidgetTree, TEXT("全屏"), ConsoleUi::ButtonIdle(), nullptr, 11);
		FullscreenButton->OnClicked.AddDynamic(this, &UDeviceCardWidget::HandleFullscreenClicked);
	}
	AddHeaderItem(FullscreenButton, 6.0f, false);

	// ---- 画面区 ----
	UOverlay* Body = WidgetTree->ConstructWidget<UOverlay>(UOverlay::StaticClass(), TEXT("CardBody"));
	if (UVerticalBoxSlot* BodySlot = Column->AddChildToVerticalBox(Body))
	{
		BodySlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
		BodySlot->SetPadding(FMargin(1.0f, 0.0f, 1.0f, 1.0f));
	}

	UBorder* VideoBack = ConsoleUi::MakePanel(WidgetTree, VideoBackColor);
	VideoBack->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
	ConsoleUi::AddOverlayFill(Body, VideoBack);

	if (VideoCanvas == nullptr)
	{
		VideoCanvas = WidgetTree->ConstructWidget<UCanvasPanel>(UCanvasPanel::StaticClass(), TEXT("VideoCanvas"));
		VideoCanvas->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
	}
	ConsoleUi::AddOverlayFill(Body, VideoCanvas);

	if (MainImage == nullptr)
	{
		MainImage = WidgetTree->ConstructWidget<UImage>(UImage::StaticClass(), TEXT("MainImage"));
		MainImage->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
	}
	if (UCanvasPanelSlot* ImageSlot = VideoCanvas->AddChildToCanvas(MainImage))
	{
		ImageSlot->SetAnchors(FAnchors(0.0f, 0.0f));
		ImageSlot->SetAlignment(FVector2D(0.0f, 0.0f));
		ImageSlot->SetAutoSize(false);
	}

	if (PipImage == nullptr)
	{
		PipImage = WidgetTree->ConstructWidget<UImage>(UImage::StaticClass(), TEXT("PipImage"));
		PipImage->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
	}
	if (UCanvasPanelSlot* PipSlot = VideoCanvas->AddChildToCanvas(PipImage))
	{
		PipSlot->SetAnchors(FAnchors(0.0f, 0.0f));
		PipSlot->SetAlignment(FVector2D(0.0f, 0.0f));
		PipSlot->SetAutoSize(false);
	}

	if (PlaceholderText == nullptr)
	{
		PlaceholderText = ConsoleUi::MakeText(WidgetTree, TEXT("等待视频流"), 11, ConsoleUi::Muted());
		PlaceholderText->SetJustification(ETextJustify::Center);
		PlaceholderText->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
	}
	if (UOverlaySlot* PlaceholderSlot = ConsoleUi::AddOverlayFill(Body, PlaceholderText))
	{
		PlaceholderSlot->SetHorizontalAlignment(HAlign_Center);
		PlaceholderSlot->SetVerticalAlignment(VAlign_Center);
	}
}

void UDeviceCardWidget::SetFullscreenMode(bool bInFullscreen)
{
	bFullscreen = bInFullscreen;
	if (FullscreenButton && FullscreenButton->GetContent() != nullptr)
	{
		if (UTextBlock* Text = Cast<UTextBlock>(FullscreenButton->GetContent()))
		{
			Text->SetText(FText::FromString(bFullscreen ? TEXT("退出全屏") : TEXT("全屏")));
		}
	}
}

void UDeviceCardWidget::Refresh(const FConsoleSlotView& SlotView, int32 InSlotIndex,
	bool bSelected, URtcConsoleSubsystem* Console)
{
	SlotIndex = InSlotIndex;
	bHasVideo = SlotView.bHasVideo;
	CachedSessionId = SlotView.SessionId;
	CachedConsole = Console;

	if (SlotIndexText)
	{
		SlotIndexText->SetText(FText::FromString(FString::Printf(TEXT("%02d"), InSlotIndex + 1)));
	}
	if (DeviceNameText)
	{
		DeviceNameText->SetText(FText::FromString(SlotView.DeviceId));
	}
	if (StatusText)
	{
		const FLinearColor StatusColor = SlotView.bConflict ? ConsoleUi::Warning()
			: SlotView.bOnline ? ConsoleUi::Accent() : ConsoleUi::Muted();
		StatusText->SetText(FText::FromString(SlotView.StatusText));
		StatusText->SetColorAndOpacity(FSlateColor(StatusColor));
	}
	if (CardBackground)
	{
		CardBackground->SetBrushColor(bSelected ? CardSelectedColor : CardIdleColor);
	}
	if (SelectButton)
	{
		SelectButton->SetBackgroundColor(bSelected ? ConsoleUi::ButtonPrimary() : ConsoleUi::ButtonIdle());
	}
}

void UDeviceCardWidget::NativeTick(const FGeometry& MyGeometry, float InDeltaTime)
{
	Super::NativeTick(MyGeometry, InDeltaTime);

	// 画面尺寸只有拿到 geometry 后才可靠，因此布局与叠框都放在这里做
	const FVector2D CanvasSize = VideoCanvas
		? VideoCanvas->GetCachedGeometry().GetLocalSize() : FVector2D::ZeroVector;
	if (CanvasSize.X <= 1.0f || CanvasSize.Y <= 1.0f)
	{
		return;
	}
	URtcConsoleSubsystem* Console = CachedConsole.Get();
	LayoutVideo(CanvasSize, CachedSessionId, Console);
	RefreshDetections(CachedSessionId, CanvasSize, Console);
}

void UDeviceCardWidget::HandleSelectClicked()
{
	OnCardAction.Broadcast(SlotIndex, false);
}

void UDeviceCardWidget::HandleFullscreenClicked()
{
	OnCardAction.Broadcast(SlotIndex, true);
}

void UDeviceCardWidget::SetBrushIfChanged(UImage* Image, UTexture2D* InTexture)
{
	if (Image == nullptr)
	{
		return;
	}
	if (InTexture == nullptr)
	{
		Image->SetVisibility(ESlateVisibility::Hidden);
		return;
	}
	Image->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
	Image->SetBrushFromTexture(InTexture, false);
}

void UDeviceCardWidget::LayoutVideo(const FVector2D& CanvasSize, int32 SessionId,
	URtcConsoleSubsystem* Console)
{
	if (!Console || SessionId == 0 || MainImage == nullptr || VideoCanvas == nullptr)
	{
		SetBrushIfChanged(MainImage, nullptr);
		SetBrushIfChanged(PipImage, nullptr);
		if (PlaceholderText) { PlaceholderText->SetVisibility(ESlateVisibility::SelfHitTestInvisible); }
		return;
	}

	const bool bBinocular = Console->GetViewMode(SessionId) == dozer::console::EViewMode::Binocular;
	const FConsoleStreamView* MainStream = Console->FindStream(SessionId,
		bBinocular ? TEXT("stereo") : TEXT("surround_grid"));
	if (MainStream == nullptr || MainStream->Texture == nullptr || MainStream->Width <= 0 || MainStream->Height <= 0)
	{
		SetBrushIfChanged(MainImage, nullptr);
		SetBrushIfChanged(PipImage, nullptr);
		if (PlaceholderText) { PlaceholderText->SetVisibility(ESlateVisibility::SelfHitTestInvisible); }
		return;
	}
	if (PlaceholderText) { PlaceholderText->SetVisibility(ESlateVisibility::Collapsed); }

	const FVideoRect Area{0.0f, 0.0f, static_cast<float>(CanvasSize.X), static_cast<float>(CanvasSize.Y)};
	// 像素交错后整幅仍是 1280×720（16:9），直接按源宽高比显示，不要再按半宽算。
	const float SourceAspect = static_cast<float>(MainStream->Width) / static_cast<float>(MainStream->Height);
	const FVideoRect Fit = dozer::console::FitAspectInRect(Area, SourceAspect);
	CachedMainSize = FVector2D(Fit.Width, Fit.Height);

	// 拟合结果变化时打一条日志（观察窗口缩放/DPI 变化后画面是否仍居中）
	if (SlotIndex == 0 && (FMath::Abs(Fit.Width - LoggedFit.X) > 1.0f || FMath::Abs(Fit.Height - LoggedFit.Y) > 1.0f))
	{
		LoggedFit = FVector2D(Fit.Width, Fit.Height);
		UE_LOG(LogRtcConsole, Log, TEXT("卡片0 视频：画布=%.0fx%.0f 源=%dx%d 拟合=%.0fx%.0f@%.1f,%.1f"),
			Area.Width, Area.Height, MainStream->Width, MainStream->Height,
			Fit.Width, Fit.Height, Fit.X, Fit.Y);
	}

	SetBrushIfChanged(MainImage, MainStream->Texture);
	if (UCanvasPanelSlot* ImageSlot = Cast<UCanvasPanelSlot>(MainImage->Slot))
	{
		ImageSlot->SetPosition(FVector2D(Fit.X, Fit.Y));
		ImageSlot->SetSize(CachedMainSize);
	}

	// 双目模式右下角再叠一个环视拼接小窗
	if (bBinocular)
	{
		const dozer::console::FVideoCompositeLayout Layout =
			dozer::console::ComputeVideoCompositeLayout(true, Area.Width, Area.Height, 4.0f);
		const dozer::console::FVideoRect& Pip = Layout.PictureInPictureBounds;
		const FConsoleStreamView* PipStream = Console->FindStream(SessionId, TEXT("surround_grid"));
		if (PipStream && PipStream->Texture && Pip.Width > 2.0f && Pip.Height > 2.0f)
		{
			SetBrushIfChanged(PipImage, PipStream->Texture);
			if (UCanvasPanelSlot* PipSlot = Cast<UCanvasPanelSlot>(PipImage->Slot))
			{
				PipSlot->SetPosition(FVector2D(Pip.X, Pip.Y));
				PipSlot->SetSize(FVector2D(Pip.Width, Pip.Height));
			}
		}
		else
		{
			SetBrushIfChanged(PipImage, nullptr);
		}
	}
	else
	{
		SetBrushIfChanged(PipImage, nullptr);
	}
}

UDetectionBoxWidget* UDeviceCardWidget::AcquireBox()
{
	if (VideoCanvas == nullptr)
	{
		return nullptr;
	}
	if (BoxPool.IsValidIndex(UsedBoxes))
	{
		return BoxPool[UsedBoxes++];
	}

	UClass* BoxClass = BoxWidgetClass ? BoxWidgetClass.Get() : UDetectionBoxWidget::StaticClass();
	UDetectionBoxWidget* Box = CreateWidget<UDetectionBoxWidget>(this, BoxClass);
	if (Box == nullptr)
	{
		return nullptr;
	}
	if (UCanvasPanelSlot* BoxSlot = VideoCanvas->AddChildToCanvas(Box))
	{
		BoxSlot->SetAnchors(FAnchors(0.0f, 0.0f));
		BoxSlot->SetOffsets(FMargin(0.0f));
		BoxSlot->SetAlignment(FVector2D(0.0f, 0.0f));
		BoxSlot->SetAutoSize(false);
	}
	Box->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
	BoxPool.Add(Box);
	++UsedBoxes;
	return Box;
}

void UDeviceCardWidget::ReleaseBoxes()
{
	for (int32 Index = UsedBoxes; Index < BoxPool.Num(); ++Index)
	{
		if (BoxPool[Index])
		{
			BoxPool[Index]->SetVisibility(ESlateVisibility::Collapsed);
		}
	}
	UsedBoxes = 0;
}

void UDeviceCardWidget::RefreshDetections(int32 SessionId, const FVector2D& CanvasSize,
	URtcConsoleSubsystem* Console)
{
	if (VideoCanvas == nullptr || Console == nullptr || SessionId == 0 ||
		CanvasSize.X <= 1.0f || CanvasSize.Y <= 1.0f)
	{
		ReleaseBoxes();
		return;
	}
	UsedBoxes = 0;

	const FVideoRect ImageRect{0.0f, 0.0f, CachedMainSize.X, CachedMainSize.Y};
	if (CachedMainSize.X <= 1.0f || CachedMainSize.Y <= 1.0f)
	{
		ReleaseBoxes();
		return;
	}

	const bool bBinocular = Console->GetViewMode(SessionId) == dozer::console::EViewMode::Binocular;
	const FNormalizedRect Full{0.0f, 0.0f, 1.0f, 1.0f};

	auto AddCamera = [&](const FString& Camera, const FNormalizedRect& Crop, const FVideoRect& Area)
	{
		TArray<FConsoleDetectionBox> Boxes;
		Console->CollectDetectionBoxes(SessionId, Camera, Boxes);
		for (const FConsoleDetectionBox& Box : Boxes)
		{
			const FNormalizedRect Source{Box.X, Box.Y, Box.X + Box.Width, Box.Y + Box.Height};
			FVideoRect Mapped;
			if (!dozer::console::MapDetectionRectToImage(Source, Crop, Area, Mapped))
			{
				continue;
			}
			UDetectionBoxWidget* Widget = AcquireBox();
			if (Widget == nullptr)
			{
				continue;
			}
			const FString Label = FString::Printf(TEXT("%d %.2f"), Box.ClassId, Box.Score);
			Widget->ApplyBox(FMargin(Mapped.X, Mapped.Y, Mapped.Width, Mapped.Height),
				ColorForClass(Box.ClassId), Label);
			if (UCanvasPanelSlot* BoxSlot = Cast<UCanvasPanelSlot>(Widget->Slot))
			{
				const float Left = FMath::Clamp(Mapped.X / CanvasSize.X, 0.0f, 1.0f);
				const float Top = FMath::Clamp(Mapped.Y / CanvasSize.Y, 0.0f, 1.0f);
				const float Right = FMath::Clamp((Mapped.X + Mapped.Width) / CanvasSize.X, Left, 1.0f);
				const float Bottom = FMath::Clamp((Mapped.Y + Mapped.Height) / CanvasSize.Y, Top, 1.0f);
				BoxSlot->SetAnchors(FAnchors(Left, Top, Right, Bottom));
				BoxSlot->SetOffsets(FMargin(0.0f));
				BoxSlot->SetAlignment(FVector2D(0.0f, 0.0f));
			}
			Widget->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
		}
	};

	if (bBinocular)
	{
		// 双目帧 = 左半幅(640×720, 左眼整幅) + 右半幅(640×720, 右眼整幅)；
		// 检测坐标是每眼 0..1 归一化 → 分别映射到各自的半幅区域。
		// 若开启了像素交错，纹理已重排成“单眼满幅、左右列交替”，两眼检测框都按整幅映射（重叠显示）。
		const FConsoleStreamView* Stereo = Console->FindStream(SessionId, TEXT("stereo"));
		const bool bInterleaved = Stereo != nullptr && Stereo->bInterleaved;
		if (bInterleaved)
		{
			AddCamera(TEXT("front_left"), Full, ImageRect);
			AddCamera(TEXT("front_right"), Full, ImageRect);
		}
		else
		{
			const FVideoRect LeftHalf{ImageRect.X, ImageRect.Y, ImageRect.Width * 0.5f, ImageRect.Height};
			const FVideoRect RightHalf{ImageRect.X + ImageRect.Width * 0.5f, ImageRect.Y,
				ImageRect.Width * 0.5f, ImageRect.Height};
			AddCamera(TEXT("front_left"), Full, LeftHalf);
			AddCamera(TEXT("front_right"), Full, RightHalf);
		}
	}
	else
	{
		AddCamera(TEXT("front"), Full, ImageRect);
	}

	for (int32 Index = UsedBoxes; Index < BoxPool.Num(); ++Index)
	{
		if (BoxPool[Index])
		{
			BoxPool[Index]->SetVisibility(ESlateVisibility::Collapsed);
		}
	}
}
