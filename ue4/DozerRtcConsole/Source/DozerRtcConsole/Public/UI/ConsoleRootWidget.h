// Copyright (c) 2026.
// 控制台主界面（UMG）：页头 + 四页（驾驶监看 / 连接与设备 / 诊断 / 设置）。
//
// 设计约定：
//  - 所有视觉元素都是标准 UMG 控件，默认布局由 C++ 在 RebuildWidget 里搭出来；
//  - 需要改版式时，做一个蓝图子类（WBP_ConsoleRoot，父类选 UConsoleRootWidget），
//    在蓝图里放同名控件（ServerStateText / PageSwitcher / MonitorGrid …）即可接管对应区域，
//    也可以通过 CardWidgetClass / SettingsWidgetClass 换成自己的卡片与设置页蓝图；
//  - 交互（按钮点击、键盘热键、手柄）都在本类里处理，蓝图不需要写逻辑。
#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "Console/RtcConsoleSubsystem.h"
#include "ConsoleRootWidget.generated.h"

class UButton;
class UConsoleSettingsWidget;
class UOverlay;
class UDeviceCardWidget;
class UProgressBar;
class UScrollBox;
class UTextBlock;
class UUniformGridPanel;
class UWidgetSwitcher;

UCLASS()
class DOZERRTCCONSOLE_API UConsoleRootWidget : public UUserWidget
{
	GENERATED_BODY()

public:
	// 蓝图可替换的卡片/设置页控件
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Console|Widgets")
	TSubclassOf<UDeviceCardWidget> CardWidgetClass;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Console|Widgets")
	TSubclassOf<UConsoleSettingsWidget> SettingsWidgetClass;

	// 蓝图已经画好控件树时默认不清空它；勾上则强制用 C++ 的默认布局（便于在默认布局上二次调整）
	UPROPERTY(EditDefaultsOnly, BlueprintReadWrite, Category = "Console|Widgets")
	bool bForceBuildDefaultLayout = false;

	int32 GetCurrentPage() const { return CurrentPage; }

protected:
	virtual TSharedRef<SWidget> RebuildWidget() override;
	virtual void NativeConstruct() override;
	virtual void NativeTick(const FGeometry& MyGeometry, float InDeltaTime) override;
	virtual FReply NativeOnKeyDown(const FGeometry& InGeometry, const FKeyEvent& InKeyEvent) override;
	virtual FReply NativeOnKeyUp(const FGeometry& InGeometry, const FKeyEvent& InKeyEvent) override;
	virtual void NativeOnFocusLost(const FFocusEvent& InFocusEvent) override;

	// ---- 蓝图可接管的关键控件 ----
	UPROPERTY(meta = (BindWidgetOptional)) UTextBlock* ServerStateText;
	UPROPERTY(meta = (BindWidgetOptional)) UWidgetSwitcher* PageSwitcher;
	UPROPERTY(meta = (BindWidgetOptional)) UUniformGridPanel* MonitorGrid;
	UPROPERTY(meta = (BindWidgetOptional)) UOverlay* MonitorRoot;
	UPROPERTY(meta = (BindWidgetOptional)) UScrollBox* LogScroll;

	// ---- 按钮回调 ----
	UFUNCTION() void HandlePage1Clicked();
	UFUNCTION() void HandlePage2Clicked();
	UFUNCTION() void HandlePage3Clicked();
	UFUNCTION() void HandlePage4Clicked();

	UFUNCTION() void HandleMonitorFullscreenClicked();

	UFUNCTION() void HandleOpenRoomClicked();
	UFUNCTION() void HandleCloseRoomClicked();
	UFUNCTION() void HandlePrevRoomClicked();
	UFUNCTION() void HandleQueryRoomsClicked();
	UFUNCTION() void HandleJoinRoomClicked();
	UFUNCTION() void HandleLeaveRoomClicked();
	UFUNCTION() void HandleTakeoverClicked();
	UFUNCTION() void HandleReleaseTakeoverClicked();
	UFUNCTION() void HandleEmergencyStopClicked();
	UFUNCTION() void HandleGearForwardClicked();
	UFUNCTION() void HandleGearNeutralClicked();
	UFUNCTION() void HandleGearReverseClicked();
	UFUNCTION() void HandleThrottleUpClicked();
	UFUNCTION() void HandleThrottleDownClicked();
	UFUNCTION() void HandleToggleViewClicked();
	UFUNCTION() void HandleSelectSlot0Clicked();
	UFUNCTION() void HandleSelectSlot1Clicked();
	UFUNCTION() void HandleSelectSlot2Clicked();
	UFUNCTION() void HandleSelectSlot3Clicked();

	UFUNCTION() void HandleVideoDebugClicked();
	UFUNCTION() void HandleCardAction(int32 SlotIndex, bool bFullscreen);

private:
	URtcConsoleSubsystem* Console() const;
	void BuildDefaultTree();
	class UPanelWidget* ResolveLayoutContainer();
	UWidget* BuildMonitorPage();
	UWidget* BuildDevicesPage();
	UWidget* BuildDiagnosticsPage();
	UWidget* BuildSettingsPage();
	void BuildHeader(class UVerticalBox* Column);

	void SwitchPage(int32 NewPage);
	void RefreshHeader();
	void RefreshMonitor();
	void RefreshDevices();
	void RefreshDiagnostics();
	void RefreshLog();
	void AppendLogLine(const FString& Line);
	void TickScreenshots();

	void StartFullscreenMonitor(int32 SlotIndex);
	void StopFullscreenMonitor();

	void HandleHotkey(const FKeyEvent& InKeyEvent);
	void UpdateInput();
	void ApplyGamepad();

	FKey KeyFor(const TCHAR* ActionName) const;

	int32 CurrentPage = 0;
	bool bTreeBuilt = false;
	bool bFullscreenMonitor = false;
	int32 FullscreenSlotIndex = INDEX_NONE;
	bool bShowVideoDebug = false;
	float LayoutTimer = 0.0f;
	bool bLayoutLogged = false;
	// -RtcShot：2 秒后逐页"先切页、半秒后再截图"，便于无人值守核对四页版式
	bool bShotPending = false;
	int32 ShotStep = 0;	// 偶数=切页/进全屏阶段，奇数=截图阶段；第 4 组验证全屏监看层

	// 页头
	class UVerticalBox* RootColumn = nullptr;
	TArray<UButton*> PageButtons;
	TArray<UTextBlock*> PageButtonLabels;

	// 驾驶监看
	UTextBlock* OnlineText = nullptr;
	TArray<UDeviceCardWidget*> Cards;
	UTextBlock* TakeoverText = nullptr;
	UTextBlock* LinkText = nullptr;
	UTextBlock* GearStateText = nullptr;
	UTextBlock* WatchdogText = nullptr;
	UTextBlock* FeedbackAgeText = nullptr;
	UTextBlock* TargetText = nullptr;
	UTextBlock* DriveSeqText = nullptr;
	UProgressBar* ThrottleBar = nullptr;
	UProgressBar* SteerBar = nullptr;
	UTextBlock* ThrottleValueText = nullptr;
	UTextBlock* SteerValueText = nullptr;
	UOverlay* FullscreenOverlay = nullptr;
	UDeviceCardWidget* FullscreenCard = nullptr;

	// 连接与设备
	UTextBlock* RoomValueText = nullptr;
	UTextBlock* RoomsText = nullptr;
	UTextBlock* MediaText = nullptr;
	UTextBlock* FeedbackText = nullptr;
	UTextBlock* ThrottleText = nullptr;
	UTextBlock* ViewModeText = nullptr;
	TArray<UButton*> SlotButtons;
	TArray<UTextBlock*> SlotButtonLabels;

	// 诊断
	UTextBlock* VideoDebugButtonText = nullptr;
	UTextBlock* StatsText = nullptr;
	int32 LastLogCount = 0;
	UConsoleSettingsWidget* SettingsWidget = nullptr;

	// 输入
	TSet<FKey> DownKeys;
	double LastGamepadThrottleSeconds = -1.0;
	double LastLateralSentSeconds = -1.0;
};
