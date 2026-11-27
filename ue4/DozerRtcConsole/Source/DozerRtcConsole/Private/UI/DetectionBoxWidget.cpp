// Copyright (c) 2026.
#include "UI/DetectionBoxWidget.h"

#include "Blueprint/WidgetTree.h"
#include "Components/Border.h"
#include "Components/CanvasPanel.h"
#include "Components/CanvasPanelSlot.h"
#include "Components/TextBlock.h"
#include "UI/ConsoleUiStyle.h"

void UDetectionBoxWidget::ApplyBox(const FMargin& InRect, const FLinearColor& InColor, const FString& InLabel)
{
	SetBoxColor(InColor);
	SetBoxLabel(InLabel);
	(void)InRect; // 位置由父级 canvas 的 anchors 决定，见 UDeviceCardWidget::RefreshBoxes
}

void UDetectionBoxWidget::SetBoxColor(const FLinearColor& InColor)
{
	CurrentColor = InColor;
	const FLinearColor Border = InColor;
	if (EdgeTop) { EdgeTop->SetBrushColor(Border); }
	if (EdgeBottom) { EdgeBottom->SetBrushColor(Border); }
	if (EdgeLeft) { EdgeLeft->SetBrushColor(Border); }
	if (EdgeRight) { EdgeRight->SetBrushColor(Border); }
	if (LabelBackground)
	{
		LabelBackground->SetBrushColor(FLinearColor(InColor.R, InColor.G, InColor.B, 0.35f));
	}
	if (LabelText)
	{
		LabelText->SetColorAndOpacity(FSlateColor(InColor));
	}
}

void UDetectionBoxWidget::SetBoxLabel(const FString& InLabel)
{
	if (LabelText)
	{
		LabelText->SetText(FText::FromString(InLabel));
	}
}

TSharedRef<SWidget> UDetectionBoxWidget::RebuildWidget()
{
	if (!bLayoutBuilt)
	{
		BuildDefaultTree();
		bLayoutBuilt = true;
	}
	return Super::RebuildWidget();
}

void UDetectionBoxWidget::BuildDefaultTree()
{
	if (!WidgetTree)
	{
		return;
	}
	if (BoxCanvas == nullptr)
	{
		BoxCanvas = Cast<UCanvasPanel>(WidgetTree->RootWidget);
	}
	if (BoxCanvas == nullptr)
	{
		BoxCanvas = WidgetTree->ConstructWidget<UCanvasPanel>(UCanvasPanel::StaticClass(), TEXT("BoxCanvas"));
		WidgetTree->RootWidget = BoxCanvas;
	}

	auto AddEdge = [this](const TCHAR* Name) -> UBorder*
	{
		UBorder* Edge = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass(), Name);
		Edge->SetBrushColor(CurrentColor);
		Edge->SetPadding(FMargin(0.0f));
		Edge->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
		if (UCanvasPanelSlot* EdgeSlot = BoxCanvas->AddChildToCanvas(Edge))
		{
			EdgeSlot->SetAnchors(FAnchors(0.0f, 0.0f, 0.0f, 0.0f));
			EdgeSlot->SetAutoSize(false);
		}
		return Edge;
	};

	EdgeTop = EdgeTop ? EdgeTop : AddEdge(TEXT("EdgeTop"));
	EdgeBottom = EdgeBottom ? EdgeBottom : AddEdge(TEXT("EdgeBottom"));
	EdgeLeft = EdgeLeft ? EdgeLeft : AddEdge(TEXT("EdgeLeft"));
	EdgeRight = EdgeRight ? EdgeRight : AddEdge(TEXT("EdgeRight"));

	if (LabelText == nullptr)
	{
		LabelText = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("LabelText"));
		LabelText->SetFont(ConsoleUi::ConsoleFont(LabelFontSize));
		LabelText->SetColorAndOpacity(FSlateColor(CurrentColor));
	}
	if (LabelBackground == nullptr)
	{
		LabelBackground = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass(), TEXT("LabelBackground"));
		LabelBackground->SetPadding(FMargin(3.0f, 0.0f));
		LabelBackground->SetBrushColor(FLinearColor(CurrentColor.R, CurrentColor.G, CurrentColor.B, 0.35f));
		LabelBackground->AddChild(LabelText);
	}
	if (UCanvasPanelSlot* LabelSlot = BoxCanvas->AddChildToCanvas(LabelBackground))
	{
		LabelSlot->SetAnchors(FAnchors(0.0f, 0.0f, 0.0f, 0.0f));
		LabelSlot->SetAutoSize(true);
	}
}

void UDetectionBoxWidget::NativeTick(const FGeometry& MyGeometry, float InDeltaTime)
{
	Super::NativeTick(MyGeometry, InDeltaTime);
	ApplyLayout(MyGeometry.GetLocalSize());
}

void UDetectionBoxWidget::ApplyLayout(const FVector2D& Size)
{
	if (!BoxCanvas)
	{
		return;
	}
	const float Width = FMath::Max(1.0f, static_cast<float>(Size.X));
	const float Height = FMath::Max(1.0f, static_cast<float>(Size.Y));
	const float Thickness = FMath::Max(1.0f, EdgeThickness);

	auto Place = [](UWidget* Widget, const FVector2D& Pos, const FVector2D& WidgetSize)
	{
		if (Widget == nullptr)
		{
			return;
		}
		if (UCanvasPanelSlot* CanvasSlot = Cast<UCanvasPanelSlot>(Widget->Slot))
		{
			CanvasSlot->SetPosition(Pos);
			CanvasSlot->SetSize(WidgetSize);
		}
	};

	Place(EdgeTop, FVector2D(0.0f, 0.0f), FVector2D(Width, Thickness));
	Place(EdgeBottom, FVector2D(0.0f, Height - Thickness), FVector2D(Width, Thickness));
	Place(EdgeLeft, FVector2D(0.0f, 0.0f), FVector2D(Thickness, Height));
	Place(EdgeRight, FVector2D(Width - Thickness, 0.0f), FVector2D(Thickness, Height));

	// 标签按文字长度估宽（UMG 的 AutoSize slot 不方便再手动定位）
	const FString Label = LabelText ? LabelText->GetText().ToString() : FString();
	const float LabelWidth = FMath::Max(24.0f, Label.Len() * LabelFontSize * 0.62f + 10.0f);
	Place(LabelBackground, FVector2D(0.0f, -14.0f), FVector2D(LabelWidth, 14.0f));
}
