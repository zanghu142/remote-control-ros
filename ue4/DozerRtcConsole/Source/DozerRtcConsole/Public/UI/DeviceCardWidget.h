// Copyright (c) 2026.
// 单台设备的画面卡片：标题栏（序号/设备名/状态/选择/全屏）+ 视频画布 + 检测框。
// 视频用 UImage 显示 UTexture2D，检测框用 UDetectionBoxWidget 以 anchors 定位。
#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "Console/RtcConsoleSubsystem.h"
#include "DeviceCardWidget.generated.h"

class UBorder;
class UButton;
class UCanvasPanel;
class UImage;
class UTextBlock;
class UDetectionBoxWidget;

DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FOnDeviceCardAction, int32, SlotIndex, bool, bFullscreen);

UCLASS()
class DOZERRTCCONSOLE_API UDeviceCardWidget : public UUserWidget
{
	GENERATED_BODY()

public:
	// 每帧由 UConsoleRootWidget 调用
	void Refresh(const FConsoleSlotView& SlotView, int32 InSlotIndex, bool bSelected, URtcConsoleSubsystem* Console);
	void SetSlotIndex(int32 InSlotIndex) { SlotIndex = InSlotIndex; }
	int32 GetSlotIndex() const { return SlotIndex; }
	void SetFullscreenMode(bool bInFullscreen);

	UPROPERTY(BlueprintAssignable, Category = "Console")
	FOnDeviceCardAction OnCardAction;

	// 蓝图可指定自己的检测框控件
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Console|Card")
	TSubclassOf<UDetectionBoxWidget> BoxWidgetClass;

protected:
	virtual TSharedRef<SWidget> RebuildWidget() override;
	virtual void NativeTick(const FGeometry& MyGeometry, float InDeltaTime) override;

	UFUNCTION() void HandleSelectClicked();
	UFUNCTION() void HandleFullscreenClicked();

	// ---- 蓝图可替换的元素（名称对不上时代码自己创建）----
	UPROPERTY(meta = (BindWidgetOptional)) UBorder* CardBackground;
	UPROPERTY(meta = (BindWidgetOptional)) UTextBlock* SlotIndexText;
	UPROPERTY(meta = (BindWidgetOptional)) UTextBlock* DeviceNameText;
	UPROPERTY(meta = (BindWidgetOptional)) UTextBlock* StatusText;
	UPROPERTY(meta = (BindWidgetOptional)) UTextBlock* PlaceholderText;
	UPROPERTY(meta = (BindWidgetOptional)) UCanvasPanel* VideoCanvas;
	UPROPERTY(meta = (BindWidgetOptional)) UImage* MainImage;
	UPROPERTY(meta = (BindWidgetOptional)) UImage* PipImage;
	UPROPERTY(meta = (BindWidgetOptional)) UButton* SelectButton;
	UPROPERTY(meta = (BindWidgetOptional)) UButton* FullscreenButton;

	UPROPERTY(EditAnywhere, Category = "Console|Card") FLinearColor CardIdleColor = FLinearColor(20.f / 255.f, 27.f / 255.f, 35.f / 255.f, 1.f);
	UPROPERTY(EditAnywhere, Category = "Console|Card") FLinearColor CardSelectedColor = FLinearColor(0.10f, 0.25f, 0.24f, 1.f);
	UPROPERTY(EditAnywhere, Category = "Console|Card") FLinearColor VideoBackColor = FLinearColor(0.055f, 0.071f, 0.09f, 1.f);

private:
	void BuildDefaultTree();
	void LayoutVideo(const FVector2D& CanvasSize, int32 SessionId, URtcConsoleSubsystem* Console);
	void RefreshDetections(int32 SessionId, const FVector2D& CanvasSize, URtcConsoleSubsystem* Console);
	void ReleaseBoxes();
	UDetectionBoxWidget* AcquireBox();
	void SetBrushIfChanged(UImage* Image, UTexture2D* InTexture);

	TWeakObjectPtr<URtcConsoleSubsystem> CachedConsole;
	// 拟合尺寸变化时打一条日志，便于排查窗口缩放 / DPI 下的画面偏移
	FVector2D LoggedFit = FVector2D(-1.0f, -1.0f);
	int32 SlotIndex = INDEX_NONE;
	bool bLayoutBuilt = false;
	bool bFullscreen = false;
	bool bHasVideo = false;
	int32 CachedSessionId = 0;
	FVector2D CachedCanvasSize = FVector2D::ZeroVector;
	FVector2D CachedMainSize = FVector2D::ZeroVector;

	TArray<UDetectionBoxWidget*> BoxPool;
	int32 UsedBoxes = 0;

	UPROPERTY(Transient) UTexture2D* MainTexture = nullptr;
	UPROPERTY(Transient) UTexture2D* PipTexture = nullptr;
};
