// Copyright (c) 2026.
// 单个检测框：用 4 条 UBorder 拼出描边 + 一个带底色的 UTextBlock 标签。
// 位置由父级 UCanvasPanel 的 anchors 决定（归一化 0..1），因此随画面尺寸自适应。
#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "DetectionBoxWidget.generated.h"

class UBorder;
class UCanvasPanel;
class UTextBlock;

UCLASS()
class DOZERRTCCONSOLE_API UDetectionBoxWidget : public UUserWidget
{
	GENERATED_BODY()

public:
	// InRect 为相对视频画布的归一化矩形（0..1）
	void ApplyBox(const FMargin& InRect, const FLinearColor& InColor, const FString& InLabel);
	void SetBoxColor(const FLinearColor& InColor);
	void SetBoxLabel(const FString& InLabel);

protected:
	virtual TSharedRef<SWidget> RebuildWidget() override;
	virtual void NativeTick(const FGeometry& MyGeometry, float InDeltaTime) override;

	// 蓝图里可以替换这些元素（名字对不上也没关系，代码自己会兜底）
	UPROPERTY(meta = (BindWidgetOptional)) UCanvasPanel* BoxCanvas;
	UPROPERTY(meta = (BindWidgetOptional)) UBorder* EdgeTop;
	UPROPERTY(meta = (BindWidgetOptional)) UBorder* EdgeBottom;
	UPROPERTY(meta = (BindWidgetOptional)) UBorder* EdgeLeft;
	UPROPERTY(meta = (BindWidgetOptional)) UBorder* EdgeRight;
	UPROPERTY(meta = (BindWidgetOptional)) UBorder* LabelBackground;
	UPROPERTY(meta = (BindWidgetOptional)) UTextBlock* LabelText;

	UPROPERTY(EditAnywhere, Category = "Console|Box") float EdgeThickness = 1.5f;
	UPROPERTY(EditAnywhere, Category = "Console|Box") int32 LabelFontSize = 10;

private:
	void BuildDefaultTree();
	void ApplyLayout(const FVector2D& Size);

	FLinearColor CurrentColor = FLinearColor::White;
	bool bLayoutBuilt = false;
};
