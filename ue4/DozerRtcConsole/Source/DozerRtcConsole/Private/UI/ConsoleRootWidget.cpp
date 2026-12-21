// Copyright (c) 2026.
#include "UI/ConsoleRootWidget.h"

#include "Blueprint/WidgetTree.h"
#include "Components/Border.h"
#include "Components/Button.h"
#include "Components/HorizontalBox.h"
#include "Components/HorizontalBoxSlot.h"
#include "Components/Overlay.h"
#include "Components/CanvasPanel.h"
#include "Components/CanvasPanelSlot.h"
#include "Components/OverlaySlot.h"
#include "Components/PanelWidget.h"
#include "Components/ProgressBar.h"
#include "Components/ScrollBox.h"
#include "Components/SizeBox.h"
#include "Components/TextBlock.h"
#include "Components/UniformGridPanel.h"
#include "Components/UniformGridSlot.h"
#include "Components/VerticalBox.h"
#include "Components/VerticalBoxSlot.h"
#include "Components/WidgetSwitcher.h"
#include "Console/RtcConsoleSettings.h"
#include "Core/CompositeLayout.h"
#include "Framework/Application/SlateApplication.h"
#include "Misc/CommandLine.h"
#include "Misc/Paths.h"
#include "UnrealClient.h"
#include "GameFramework/PlayerController.h"
#include "HAL/PlatformTime.h"
#include "UI/ConsoleSettingsWidget.h"
#include "UI/ConsoleUiStyle.h"
#include "UI/DeviceCardWidget.h"
#include "DozerRtcConsole.h"

namespace
{
	constexpr float kPagePadding = 16.0f;
	constexpr float kHeaderHeight = 60.0f;

	UHorizontalBox* MakeHBox(UWidgetTree* Tree, const FName& Name = NAME_None)
	{
		return Tree->ConstructWidget<UHorizontalBox>(UHorizontalBox::StaticClass(), Name);
	}

	UVerticalBox* MakeVBox(UWidgetTree* Tree, const FName& Name = NAME_None)
	{
		return Tree->ConstructWidget<UVerticalBox>(UVerticalBox::StaticClass(), Name);
	}

	void AddAutoV(UVerticalBox* Box, UWidget* Child, const FMargin& Padding = FMargin(0.0f))
	{
		if (UVerticalBoxSlot* ChildSlot = Box->AddChildToVerticalBox(Child))
		{
			ChildSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
			ChildSlot->SetPadding(Padding);
		}
	}

	void AddFillV(UVerticalBox* Box, UWidget* Child, float Weight = 1.0f, const FMargin& Padding = FMargin(0.0f))
	{
		if (UVerticalBoxSlot* ChildSlot = Box->AddChildToVerticalBox(Child))
		{
			FSlateChildSize Size(ESlateSizeRule::Fill);
			Size.Value = Weight;
			ChildSlot->SetSize(Size);
			ChildSlot->SetPadding(Padding);
		}
	}

	void AddAutoH(UHorizontalBox* Box, UWidget* Child, const FMargin& Padding = FMargin(0.0f),
		bool bFill = false, float Weight = 1.0f)
	{
		if (UHorizontalBoxSlot* ChildSlot = Box->AddChildToHorizontalBox(Child))
		{
			if (bFill)
			{
				FSlateChildSize Size(ESlateSizeRule::Fill);
				Size.Value = Weight;
				ChildSlot->SetSize(Size);
				// 填充槽位必须纵向也填满，否则整块内容会缩成内容高度并垂直居中
				ChildSlot->SetVerticalAlignment(VAlign_Fill);
			}
			else
			{
				ChildSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
				ChildSlot->SetVerticalAlignment(VAlign_Center);
			}
			ChildSlot->SetPadding(Padding);
		}
	}

	USizeBox* WrapWidth(UWidgetTree* Tree, float Width, UWidget* Content)
	{
		USizeBox* Box = Tree->ConstructWidget<USizeBox>(USizeBox::StaticClass());
		Box->SetWidthOverride(Width);
		Box->AddChild(Content);
		return Box;
	}

	USizeBox* WrapHeight(UWidgetTree* Tree, float Height, UWidget* Content)
	{
		USizeBox* Box = Tree->ConstructWidget<USizeBox>(USizeBox::StaticClass());
		Box->SetHeightOverride(Height);
		Box->AddChild(Content);
		return Box;
	}

	UBorder* MakeCard(UWidgetTree* Tree, UWidget* Content, const FMargin& Padding)
	{
		UBorder* Panel = ConsoleUi::MakePanel(Tree, ConsoleUi::Surface(), Padding);
		if (Content)
		{
			Panel->AddChild(Content);
		}
		return Panel;
	}

	FString ServerStateToText(ERtcServerState State)
	{
		switch (State)
		{
		case ERtcServerState::Disconnected: return TEXT("未连接");
		case ERtcServerState::Connecting: return TEXT("连接中");
		case ERtcServerState::Logined: return TEXT("已登录");
		case ERtcServerState::Reconnecting: return TEXT("重连中");
		case ERtcServerState::Failed: return TEXT("连接失败");
		default: return TEXT("未知");
		}
	}

	FString GearText(EGear Gear)
	{
		switch (Gear)
		{
		case EGear::Forward: return TEXT("前进");
		case EGear::Reverse: return TEXT("倒档");
		default: return TEXT("空档");
		}
	}
}

// ---------------------------------------------------------------------------
// 构建
// ---------------------------------------------------------------------------
TSharedRef<SWidget> UConsoleRootWidget::RebuildWidget()
{
	bIsFocusable = true;
	if (!bTreeBuilt)
	{
		bTreeBuilt = true;

		// 蓝图里已经摆好控件（能绑定到关键控件）时优先用蓝图版式
		const bool bBlueprintHasLayout = ServerStateText != nullptr && PageSwitcher != nullptr &&
			MonitorGrid != nullptr && !bForceBuildDefaultLayout;
		if (bBlueprintHasLayout)
		{
			UE_LOG(LogRtcConsole, Log, TEXT("使用蓝图提供的控制台界面"));
		}
		else if (ResolveLayoutContainer() != nullptr)
		{
			BuildDefaultTree();
		}
		else
		{
			UE_LOG(LogRtcConsole, Warning,
				TEXT("蓝图根面板已有自定义内容且缺少关键控件（ServerStateText / PageSwitcher / MonitorGrid），已跳过默认布局"));
		}
	}
	return Super::RebuildWidget();
}

void UConsoleRootWidget::NativeConstruct()
{
	Super::NativeConstruct();
	bIsFocusable = true;
	SetKeyboardFocus();
	LastLogCount = 0;
	bShotPending = FParse::Param(FCommandLine::Get(), TEXT("RtcShot"));

	const int32 CardCount = Cards.Num();
	UE_LOG(LogRtcConsole, Log, TEXT("UMG 控制台界面已构建：页数=%d 卡片=%d"),
		PageSwitcher ? PageSwitcher->GetChildrenCount() : 0, CardCount);
}

URtcConsoleSubsystem* UConsoleRootWidget::Console() const
{
	UGameInstance* GameInstance = GetGameInstance();
	return GameInstance ? GameInstance->GetSubsystem<URtcConsoleSubsystem>() : nullptr;
}

UPanelWidget* UConsoleRootWidget::ResolveLayoutContainer()
{
	if (WidgetTree == nullptr)
	{
		return nullptr;
	}
	if (WidgetTree->RootWidget == nullptr)
	{
		// 纯 C++ 控件：自己建根
		UOverlay* Root = WidgetTree->ConstructWidget<UOverlay>(UOverlay::StaticClass(), TEXT("RootOverlay"));
		WidgetTree->RootWidget = Root;
		return Root;
	}
	// 蓝图给了根面板：空的就挂进去，已有内容就尊重设计者
	UPanelWidget* Container = Cast<UPanelWidget>(WidgetTree->RootWidget);
	if (Container != nullptr && Container->GetChildrenCount() == 0)
	{
		return Container;
	}
	return nullptr;
}

void UConsoleRootWidget::BuildDefaultTree()
{
	if (!WidgetTree)
	{
		return;
	}

	UPanelWidget* Container = ResolveLayoutContainer();
	if (Container == nullptr)
	{
		return;
	}

	UOverlay* Root = Cast<UOverlay>(Container);
	if (Root == nullptr)
	{
		Root = WidgetTree->ConstructWidget<UOverlay>(UOverlay::StaticClass(), TEXT("RootOverlay"));
		Container->AddChild(Root);
		if (UCanvasPanelSlot* CanvasSlot = Cast<UCanvasPanelSlot>(Root->Slot))
		{
			CanvasSlot->SetAnchors(FAnchors(0.0f, 0.0f, 1.0f, 1.0f));
			CanvasSlot->SetOffsets(FMargin(0.0f));
		}
	}

	UBorder* Background = ConsoleUi::MakePanel(WidgetTree, ConsoleUi::Background());
	Background->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
	ConsoleUi::AddOverlayFill(Root, Background);

	// 主列（页头 + 内容）必须填满整个 Overlay，否则只会按内容尺寸停在左上角
	UVerticalBox* Column = MakeVBox(WidgetTree, TEXT("RootColumn"));
	RootColumn = Column;
	ConsoleUi::AddOverlayFill(Root, Column);

	BuildHeader(Column);

	if (PageSwitcher == nullptr)
	{
		PageSwitcher = WidgetTree->ConstructWidget<UWidgetSwitcher>(UWidgetSwitcher::StaticClass(), TEXT("PageSwitcher"));
	}
	if (UVerticalBoxSlot* SwitcherSlot = Column->AddChildToVerticalBox(PageSwitcher))
	{
		SwitcherSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
	}

	// 页签按固定顺序添加，SwitchPage 依赖这个顺序
	PageSwitcher->AddChild(BuildMonitorPage());
	PageSwitcher->AddChild(BuildDevicesPage());
	PageSwitcher->AddChild(BuildDiagnosticsPage());
	PageSwitcher->AddChild(BuildSettingsPage());
	PageSwitcher->SetActiveWidgetIndex(0);

	// 全屏监看覆盖层
	FullscreenOverlay = WidgetTree->ConstructWidget<UOverlay>(UOverlay::StaticClass(), TEXT("FullscreenOverlay"));
	FullscreenOverlay->SetVisibility(ESlateVisibility::Collapsed);
	ConsoleUi::AddOverlayFill(Root, FullscreenOverlay);

	UBorder* FullscreenBack = ConsoleUi::MakePanel(WidgetTree, ConsoleUi::Background());
	FullscreenBack->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
	ConsoleUi::AddOverlayFill(FullscreenOverlay, FullscreenBack);

	UVerticalBox* FullscreenColumn = MakeVBox(WidgetTree);
	ConsoleUi::AddOverlayFill(FullscreenOverlay, FullscreenColumn, FMargin(8.0f));

	UClass* CardClass = CardWidgetClass ? CardWidgetClass.Get() : UDeviceCardWidget::StaticClass();
	FullscreenCard = CreateWidget<UDeviceCardWidget>(this, CardClass);
	if (FullscreenCard)
	{
		FullscreenCard->OnCardAction.AddDynamic(this, &UConsoleRootWidget::HandleCardAction);
		FullscreenCard->SetFullscreenMode(true);
		AddFillV(FullscreenColumn, FullscreenCard);
	}
	UTextBlock* Hint = ConsoleUi::MakeText(WidgetTree, TEXT("ESC 退出全屏监看"), 11, ConsoleUi::Muted());
	AddAutoV(FullscreenColumn, Hint, FMargin(8.0f, 4.0f, 0.0f, 0.0f));
}

void UConsoleRootWidget::BuildHeader(UVerticalBox* Column)
{
	UHorizontalBox* Header = MakeHBox(WidgetTree, TEXT("Header"));
	Header->SetVisibility(ESlateVisibility::Visible);
	UBorder* HeaderPanel = MakeCard(WidgetTree, Header, FMargin(16.0f, 10.0f));
	HeaderPanel->SetBrushColor(ConsoleUi::Surface());

	// 标志
	UBorder* Logo = ConsoleUi::MakePanel(WidgetTree, FLinearColor(35.f / 255.f, 127.f / 255.f, 112.f / 255.f, 1.0f));
	USizeBox* LogoBox = WidgetTree->ConstructWidget<USizeBox>(USizeBox::StaticClass());
	LogoBox->SetWidthOverride(28.0f);
	LogoBox->SetHeightOverride(28.0f);
	LogoBox->AddChild(Logo);
	AddAutoH(Header, LogoBox, FMargin(0.0f, 0.0f, 10.0f, 0.0f));

	AddAutoH(Header, ConsoleUi::MakeText(WidgetTree, TEXT("控制台"), 15, ConsoleUi::Text(), true),
		FMargin(0.0f, 0.0f, 24.0f, 0.0f));

	const TCHAR* PageNames[] = {TEXT("驾驶监看"), TEXT("连接与设备"), TEXT("诊断"), TEXT("设置")};
	for (int32 Index = 0; Index < 4; ++Index)
	{
		UTextBlock* Label = nullptr;
		UButton* Button = ConsoleUi::MakeButton(WidgetTree, PageNames[Index], ConsoleUi::Surface(), &Label, 13);
		AddAutoH(Header, Button, FMargin(0.0f, 0.0f, 6.0f, 0.0f));
		PageButtons.Add(Button);
		PageButtonLabels.Add(Label);
	}
	PageButtons[0]->OnClicked.AddDynamic(this, &UConsoleRootWidget::HandlePage1Clicked);
	PageButtons[1]->OnClicked.AddDynamic(this, &UConsoleRootWidget::HandlePage2Clicked);
	PageButtons[2]->OnClicked.AddDynamic(this, &UConsoleRootWidget::HandlePage3Clicked);
	PageButtons[3]->OnClicked.AddDynamic(this, &UConsoleRootWidget::HandlePage4Clicked);

	// 占位撑开，把服务状态推到右侧
	AddAutoH(Header, WidgetTree->ConstructWidget<USizeBox>(USizeBox::StaticClass()), FMargin(0.0f), true);

	if (ServerStateText == nullptr)
	{
		ServerStateText = ConsoleUi::MakeText(WidgetTree, TEXT("未连接"), 12, ConsoleUi::Muted());
	}
	UBorder* Badge = MakeCard(WidgetTree, ServerStateText, FMargin(10.0f, 4.0f));
	AddAutoH(Header, Badge);

	AddAutoV(Column, WrapHeight(WidgetTree, kHeaderHeight, HeaderPanel));
}

UWidget* UConsoleRootWidget::BuildMonitorPage()
{
	UOverlay* Page = WidgetTree->ConstructWidget<UOverlay>(UOverlay::StaticClass(), TEXT("MonitorPage"));
	if (MonitorRoot == nullptr)
	{
		MonitorRoot = Page;
	}
	UVerticalBox* Column = MakeVBox(WidgetTree);
	ConsoleUi::AddOverlayFill(Page, Column, FMargin(kPagePadding, 8.0f, kPagePadding, kPagePadding));

	// 标题行
	UHorizontalBox* TitleRow = MakeHBox(WidgetTree);
	AddAutoH(TitleRow, ConsoleUi::MakeText(WidgetTree, TEXT("驾驶监看"), 17, ConsoleUi::Text(), true),
		FMargin(0.0f, 0.0f, 12.0f, 0.0f));
	OnlineText = ConsoleUi::MakeText(WidgetTree, TEXT("0 / 4 在线"), 12, ConsoleUi::Muted());
	AddAutoH(TitleRow, OnlineText, FMargin(0.0f, 0.0f, 12.0f, 0.0f));
	AddAutoH(TitleRow, WidgetTree->ConstructWidget<USizeBox>(USizeBox::StaticClass()), FMargin(0.0f), true);
	AddAutoH(TitleRow, ConsoleUi::MakeText(WidgetTree,
		TEXT("接管 C   退出 Q   急停 X   双目/环视 S   交错 I"), 11, ConsoleUi::Muted()), FMargin(0.0f, 0.0f, 12.0f, 0.0f));
	UButton* FullscreenButton = ConsoleUi::MakeButton(WidgetTree, TEXT("全屏监看"), ConsoleUi::ButtonPrimary(), nullptr, 12);
	FullscreenButton->OnClicked.AddDynamic(this, &UConsoleRootWidget::HandleMonitorFullscreenClicked);
	AddAutoH(TitleRow, FullscreenButton);
	AddAutoV(Column, WrapHeight(WidgetTree, 32.0f, TitleRow), FMargin(0.0f, 0.0f, 0.0f, 8.0f));

	// 2x2 设备卡片
	if (MonitorGrid == nullptr)
	{
		MonitorGrid = WidgetTree->ConstructWidget<UUniformGridPanel>(UUniformGridPanel::StaticClass(), TEXT("MonitorGrid"));
		MonitorGrid->SetSlotPadding(FMargin(5.0f));
	}
	UClass* CardClass = CardWidgetClass ? CardWidgetClass.Get() : UDeviceCardWidget::StaticClass();
	for (int32 Index = 0; Index < 4; ++Index)
	{
		UDeviceCardWidget* Card = CreateWidget<UDeviceCardWidget>(this, CardClass);
		if (Card == nullptr)
		{
			continue;
		}
		Card->SetSlotIndex(Index);
		Card->OnCardAction.AddDynamic(this, &UConsoleRootWidget::HandleCardAction);
		if (UUniformGridSlot* GridSlot = MonitorGrid->AddChildToUniformGrid(Card, Index / 2, Index % 2))
		{
			GridSlot->SetHorizontalAlignment(HAlign_Fill);
			GridSlot->SetVerticalAlignment(VAlign_Fill);
		}
		Cards.Add(Card);
	}
	AddFillV(Column, MonitorGrid);

	// 状态条
	UVerticalBox* StatusColumn = MakeVBox(WidgetTree);
	UHorizontalBox* Row1 = MakeHBox(WidgetTree);
	TakeoverText = ConsoleUi::MakeText(WidgetTree, TEXT("待命"), 13, ConsoleUi::Muted(), true);
	AddAutoH(Row1, TakeoverText, FMargin(0.0f, 0.0f, 16.0f, 0.0f));

	AddAutoH(Row1, ConsoleUi::MakeText(WidgetTree, TEXT("控制链路"), 10, ConsoleUi::Muted()));
	LinkText = ConsoleUi::MakeText(WidgetTree, TEXT("未就绪"), 12, ConsoleUi::Danger());
	AddAutoH(Row1, LinkText, FMargin(6.0f, 0.0f, 16.0f, 0.0f));

	AddAutoH(Row1, ConsoleUi::MakeText(WidgetTree, TEXT("档位"), 10, ConsoleUi::Muted()));
	GearStateText = ConsoleUi::MakeText(WidgetTree, TEXT("-"), 12, ConsoleUi::Text());
	AddAutoH(Row1, GearStateText, FMargin(6.0f, 0.0f, 16.0f, 0.0f));

	AddAutoH(Row1, ConsoleUi::MakeText(WidgetTree, TEXT("看门狗"), 10, ConsoleUi::Muted()));
	WatchdogText = ConsoleUi::MakeText(WidgetTree, TEXT("等待反馈"), 12, ConsoleUi::Muted());
	AddAutoH(Row1, WatchdogText, FMargin(6.0f, 0.0f, 16.0f, 0.0f));

	AddAutoH(Row1, ConsoleUi::MakeText(WidgetTree, TEXT("反馈间隔"), 10, ConsoleUi::Muted()));
	FeedbackAgeText = ConsoleUi::MakeText(WidgetTree, TEXT("-"), 12, ConsoleUi::Text());
	AddAutoH(Row1, FeedbackAgeText, FMargin(6.0f, 0.0f, 16.0f, 0.0f));

	AddAutoH(Row1, WidgetTree->ConstructWidget<USizeBox>(USizeBox::StaticClass()), FMargin(0.0f), true);
	TargetText = ConsoleUi::MakeText(WidgetTree, TEXT("目标设备：未选择"), 11, ConsoleUi::Muted());
	AddAutoH(Row1, TargetText);
	AddAutoV(StatusColumn, Row1);

	UHorizontalBox* Row2 = MakeHBox(WidgetTree);
	AddAutoH(Row2, ConsoleUi::MakeText(WidgetTree, TEXT("油门"), 10, ConsoleUi::Muted()), FMargin(0.0f, 0.0f, 6.0f, 0.0f));
	ThrottleBar = ConsoleUi::MakeBar(WidgetTree, ConsoleUi::Accent());
	USizeBox* ThrottleBox = WidgetTree->ConstructWidget<USizeBox>(USizeBox::StaticClass());
	ThrottleBox->SetWidthOverride(180.0f);
	ThrottleBox->SetHeightOverride(10.0f);
	ThrottleBox->AddChild(ThrottleBar);
	AddAutoH(Row2, ThrottleBox, FMargin(0.0f, 0.0f, 8.0f, 0.0f));
	ThrottleValueText = ConsoleUi::MakeText(WidgetTree, TEXT("0.00"), 11, ConsoleUi::Text());
	AddAutoH(Row2, ThrottleValueText, FMargin(0.0f, 0.0f, 20.0f, 0.0f));

	AddAutoH(Row2, ConsoleUi::MakeText(WidgetTree, TEXT("方向盘"), 10, ConsoleUi::Muted()), FMargin(0.0f, 0.0f, 6.0f, 0.0f));
	SteerBar = ConsoleUi::MakeBar(WidgetTree, ConsoleUi::Warning());
	USizeBox* SteerBox = WidgetTree->ConstructWidget<USizeBox>(USizeBox::StaticClass());
	SteerBox->SetWidthOverride(220.0f);
	SteerBox->SetHeightOverride(10.0f);
	SteerBox->AddChild(SteerBar);
	AddAutoH(Row2, SteerBox, FMargin(0.0f, 0.0f, 8.0f, 0.0f));
	SteerValueText = ConsoleUi::MakeText(WidgetTree, TEXT("0°"), 11, ConsoleUi::Text());
	AddAutoH(Row2, SteerValueText, FMargin(0.0f, 0.0f, 20.0f, 0.0f));

	AddAutoH(Row2, WidgetTree->ConstructWidget<USizeBox>(USizeBox::StaticClass()), FMargin(0.0f), true);
	DriveSeqText = ConsoleUi::MakeText(WidgetTree, TEXT("seq 0"), 11, ConsoleUi::Muted());
	AddAutoH(Row2, DriveSeqText);
	AddAutoV(StatusColumn, Row2, FMargin(0.0f, 6.0f, 0.0f, 0.0f));

	UBorder* StatusPanel = MakeCard(WidgetTree, StatusColumn, FMargin(14.0f, 8.0f));
	AddAutoV(Column, WrapHeight(WidgetTree, 78.0f, StatusPanel), FMargin(0.0f, 8.0f, 0.0f, 0.0f));

	return Page;
}

UWidget* UConsoleRootWidget::BuildDevicesPage()
{
	UHorizontalBox* Page = MakeHBox(WidgetTree, TEXT("DevicesPage"));
	Page->SetVisibility(ESlateVisibility::Visible);

	auto MakeRowButtons = [this](UButton* A, UButton* B) -> UWidget*
	{
		UHorizontalBox* Row = MakeHBox(WidgetTree);
		if (A) { AddAutoH(Row, A, FMargin(0.0f, 0.0f, 8.0f, 0.0f)); }
		if (B) { AddAutoH(Row, B); }
		return Row;
	};

	// 左：会话与媒体
	UVerticalBox* Left = MakeVBox(WidgetTree);
	AddAutoV(Left, ConsoleUi::MakeText(WidgetTree, TEXT("房间会话"), 12, ConsoleUi::Text(), true),
		FMargin(0.0f, 0.0f, 0.0f, 6.0f));
	RoomValueText = ConsoleUi::MakeText(WidgetTree, TEXT("房间  /  test1"), 12, ConsoleUi::Muted());
	AddAutoV(Left, RoomValueText, FMargin(0.0f, 0.0f, 0.0f, 6.0f));

	UButton* OpenRoom = ConsoleUi::MakeButton(WidgetTree, TEXT("创建房间"), ConsoleUi::ButtonPrimary());
	OpenRoom->OnClicked.AddDynamic(this, &UConsoleRootWidget::HandleOpenRoomClicked);
	UButton* CloseRoom = ConsoleUi::MakeButton(WidgetTree, TEXT("关闭房间"), ConsoleUi::ButtonIdle());
	CloseRoom->OnClicked.AddDynamic(this, &UConsoleRootWidget::HandleCloseRoomClicked);
	AddAutoV(Left, MakeRowButtons(OpenRoom, CloseRoom), FMargin(0.0f, 0.0f, 0.0f, 6.0f));

	UHorizontalBox* RoomRow = MakeHBox(WidgetTree);
	UButton* PrevRoom = ConsoleUi::MakeButton(WidgetTree, TEXT("<"), ConsoleUi::ButtonIdle());
	PrevRoom->OnClicked.AddDynamic(this, &UConsoleRootWidget::HandlePrevRoomClicked);
	AddAutoH(RoomRow, PrevRoom, FMargin(0.0f, 0.0f, 6.0f, 0.0f));
	RoomsText = ConsoleUi::MakeText(WidgetTree, TEXT("（无）"), 12, ConsoleUi::Text());
	AddAutoH(RoomRow, RoomsText, FMargin(0.0f), true);
	UButton* Query = ConsoleUi::MakeButton(WidgetTree, TEXT("查询"), ConsoleUi::ButtonIdle());
	Query->OnClicked.AddDynamic(this, &UConsoleRootWidget::HandleQueryRoomsClicked);
	AddAutoH(RoomRow, Query);
	// 定宽包装必须配 HAlign_Left：槽位若是 Fill，SizeBox 会被拉满，宽度覆盖失效
	if (UVerticalBoxSlot* RoomRowSlot = Left->AddChildToVerticalBox(WrapWidth(WidgetTree, 420.0f, RoomRow)))
	{
		RoomRowSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
		RoomRowSlot->SetHorizontalAlignment(HAlign_Left);
		RoomRowSlot->SetPadding(FMargin(0.0f, 0.0f, 0.0f, 6.0f));
	}

	UButton* JoinRoom = ConsoleUi::MakeButton(WidgetTree, TEXT("加入房间"), ConsoleUi::ButtonPrimary());
	JoinRoom->OnClicked.AddDynamic(this, &UConsoleRootWidget::HandleJoinRoomClicked);
	UButton* LeaveRoom = ConsoleUi::MakeButton(WidgetTree, TEXT("离开房间"), ConsoleUi::ButtonIdle());
	LeaveRoom->OnClicked.AddDynamic(this, &UConsoleRootWidget::HandleLeaveRoomClicked);
	AddAutoV(Left, MakeRowButtons(JoinRoom, LeaveRoom), FMargin(0.0f, 0.0f, 0.0f, 14.0f));

	AddAutoV(Left, ConsoleUi::MakeText(WidgetTree, TEXT("媒体设备"), 12, ConsoleUi::Text(), true),
		FMargin(0.0f, 0.0f, 0.0f, 6.0f));
	MediaText = ConsoleUi::MakeText(WidgetTree, TEXT("-"), 11, ConsoleUi::Muted());
	MediaText->SetAutoWrapText(true);
	AddAutoV(Left, MediaText, FMargin(0.0f, 0.0f, 0.0f, 14.0f));

	AddAutoV(Left, ConsoleUi::MakeText(WidgetTree, TEXT("设备槽位"), 12, ConsoleUi::Text(), true),
		FMargin(0.0f, 0.0f, 0.0f, 6.0f));
	for (int32 Index = 0; Index < 4; ++Index)
	{
		UTextBlock* Label = nullptr;
		UButton* SlotButton = ConsoleUi::MakeButton(WidgetTree, TEXT("-"), ConsoleUi::ButtonIdle(), &Label, 11);
		AddAutoV(Left, SlotButton, FMargin(0.0f, 0.0f, 0.0f, 4.0f));
		SlotButtons.Add(SlotButton);
		SlotButtonLabels.Add(Label);
	}
	SlotButtons[0]->OnClicked.AddDynamic(this, &UConsoleRootWidget::HandleSelectSlot0Clicked);
	SlotButtons[1]->OnClicked.AddDynamic(this, &UConsoleRootWidget::HandleSelectSlot1Clicked);
	SlotButtons[2]->OnClicked.AddDynamic(this, &UConsoleRootWidget::HandleSelectSlot2Clicked);
	SlotButtons[3]->OnClicked.AddDynamic(this, &UConsoleRootWidget::HandleSelectSlot3Clicked);

	AddAutoH(Page, MakeCard(WidgetTree, Left, FMargin(16.0f, 14.0f)), FMargin(kPagePadding, 8.0f, 5.0f, kPagePadding), true, 0.55f);

	// 右：设备反馈与控制
	UVerticalBox* Right = MakeVBox(WidgetTree);
	AddAutoV(Right, ConsoleUi::MakeText(WidgetTree, TEXT("设备反馈"), 12, ConsoleUi::Text(), true),
		FMargin(0.0f, 0.0f, 0.0f, 6.0f));
	FeedbackText = ConsoleUi::MakeText(WidgetTree, TEXT("-"), 11, ConsoleUi::Muted());
	FeedbackText->SetAutoWrapText(true);
	AddAutoV(Right, FeedbackText, FMargin(0.0f, 0.0f, 0.0f, 12.0f));

	AddAutoV(Right, ConsoleUi::MakeText(WidgetTree, TEXT("控制"), 12, ConsoleUi::Text(), true),
		FMargin(0.0f, 0.0f, 0.0f, 6.0f));

	UButton* Takeover = ConsoleUi::MakeButton(WidgetTree, TEXT("接管 (C)"), ConsoleUi::ButtonPrimary());
	Takeover->OnClicked.AddDynamic(this, &UConsoleRootWidget::HandleTakeoverClicked);
	UButton* Release = ConsoleUi::MakeButton(WidgetTree, TEXT("退出 (Q)"), ConsoleUi::ButtonIdle());
	Release->OnClicked.AddDynamic(this, &UConsoleRootWidget::HandleReleaseTakeoverClicked);
	UButton* Emergency = ConsoleUi::MakeButton(WidgetTree, TEXT("急停 (X)"), ConsoleUi::ButtonIdle());
	Emergency->OnClicked.AddDynamic(this, &UConsoleRootWidget::HandleEmergencyStopClicked);
	UHorizontalBox* ControlRow1 = MakeHBox(WidgetTree);
	AddAutoH(ControlRow1, Takeover, FMargin(0.0f, 0.0f, 8.0f, 0.0f));
	AddAutoH(ControlRow1, Release, FMargin(0.0f, 0.0f, 8.0f, 0.0f));
	AddAutoH(ControlRow1, Emergency);
	AddAutoV(Right, ControlRow1, FMargin(0.0f, 0.0f, 0.0f, 6.0f));

	UButton* GearForward = ConsoleUi::MakeButton(WidgetTree, TEXT("前进档 D"), ConsoleUi::ButtonIdle());
	GearForward->OnClicked.AddDynamic(this, &UConsoleRootWidget::HandleGearForwardClicked);
	UButton* GearNeutral = ConsoleUi::MakeButton(WidgetTree, TEXT("空档 N"), ConsoleUi::ButtonIdle());
	GearNeutral->OnClicked.AddDynamic(this, &UConsoleRootWidget::HandleGearNeutralClicked);
	UButton* GearReverse = ConsoleUi::MakeButton(WidgetTree, TEXT("倒档 R"), ConsoleUi::ButtonIdle());
	GearReverse->OnClicked.AddDynamic(this, &UConsoleRootWidget::HandleGearReverseClicked);
	UHorizontalBox* ControlRow2 = MakeHBox(WidgetTree);
	AddAutoH(ControlRow2, GearForward, FMargin(0.0f, 0.0f, 8.0f, 0.0f));
	AddAutoH(ControlRow2, GearNeutral, FMargin(0.0f, 0.0f, 8.0f, 0.0f));
	AddAutoH(ControlRow2, GearReverse);
	AddAutoV(Right, ControlRow2, FMargin(0.0f, 0.0f, 0.0f, 6.0f));

	UHorizontalBox* ControlRow3 = MakeHBox(WidgetTree);
	UButton* ThrottleDown = ConsoleUi::MakeButton(WidgetTree, TEXT("油门 -"), ConsoleUi::ButtonIdle());
	ThrottleDown->OnClicked.AddDynamic(this, &UConsoleRootWidget::HandleThrottleDownClicked);
	AddAutoH(ControlRow3, ThrottleDown, FMargin(0.0f, 0.0f, 8.0f, 0.0f));
	ThrottleText = ConsoleUi::MakeText(WidgetTree, TEXT("0.00"), 13, ConsoleUi::Text(), true);
	AddAutoH(ControlRow3, ThrottleText, FMargin(0.0f, 0.0f, 8.0f, 0.0f));
	UButton* ThrottleUp = ConsoleUi::MakeButton(WidgetTree, TEXT("油门 +"), ConsoleUi::ButtonIdle());
	ThrottleUp->OnClicked.AddDynamic(this, &UConsoleRootWidget::HandleThrottleUpClicked);
	AddAutoH(ControlRow3, ThrottleUp, FMargin(0.0f, 0.0f, 8.0f, 0.0f));
	ViewModeText = ConsoleUi::MakeText(WidgetTree, TEXT("双目"), 11, ConsoleUi::Muted());
	AddAutoH(ControlRow3, ViewModeText, FMargin(0.0f, 0.0f, 8.0f, 0.0f));
	UButton* ToggleView = ConsoleUi::MakeButton(WidgetTree, TEXT("切换视角 (S)"), ConsoleUi::ButtonIdle());
	ToggleView->OnClicked.AddDynamic(this, &UConsoleRootWidget::HandleToggleViewClicked);
	AddAutoH(ControlRow3, ToggleView);
	AddAutoV(Right, ControlRow3);

	AddAutoH(Page, MakeCard(WidgetTree, Right, FMargin(16.0f, 14.0f)), FMargin(5.0f, 8.0f, kPagePadding, kPagePadding), true, 0.45f);

	return Page;
}

UWidget* UConsoleRootWidget::BuildDiagnosticsPage()
{
	UVerticalBox* Page = MakeVBox(WidgetTree, TEXT("DiagnosticsPage"));
	Page->SetVisibility(ESlateVisibility::Visible);

	UHorizontalBox* TitleRow = MakeHBox(WidgetTree);
	AddAutoH(TitleRow, ConsoleUi::MakeText(WidgetTree, TEXT("诊断"), 17, ConsoleUi::Text(), true),
		FMargin(0.0f, 0.0f, 12.0f, 0.0f));
	AddAutoH(TitleRow, WidgetTree->ConstructWidget<USizeBox>(USizeBox::StaticClass()), FMargin(0.0f), true);
	UButton* DebugButton = ConsoleUi::MakeButton(WidgetTree, TEXT("视频调试信息"), ConsoleUi::ButtonIdle(), &VideoDebugButtonText, 12);
	DebugButton->OnClicked.AddDynamic(this, &UConsoleRootWidget::HandleVideoDebugClicked);
	AddAutoH(TitleRow, DebugButton);
	AddAutoV(Page, TitleRow, FMargin(kPagePadding, 8.0f, kPagePadding, 8.0f));

	StatsText = ConsoleUi::MakeText(WidgetTree, TEXT("暂无统计"), 11, ConsoleUi::Muted());
	StatsText->SetAutoWrapText(true);
	AddFillV(Page, MakeCard(WidgetTree, StatsText, FMargin(14.0f, 12.0f)), 0.45f,
		FMargin(kPagePadding, 0.0f, kPagePadding, 5.0f));

	if (LogScroll == nullptr)
	{
		LogScroll = WidgetTree->ConstructWidget<UScrollBox>(UScrollBox::StaticClass(), TEXT("LogScroll"));
	}
	AddFillV(Page, MakeCard(WidgetTree, LogScroll, FMargin(12.0f, 10.0f)), 0.55f,
		FMargin(kPagePadding, 5.0f, kPagePadding, kPagePadding));

	return Page;
}

UWidget* UConsoleRootWidget::BuildSettingsPage()
{
	UClass* WidgetClass = SettingsWidgetClass ? SettingsWidgetClass.Get() : UConsoleSettingsWidget::StaticClass();
	SettingsWidget = CreateWidget<UConsoleSettingsWidget>(this, WidgetClass);
	if (SettingsWidget == nullptr)
	{
		return WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass(), TEXT("SettingsFallback"));
	}

	UVerticalBox* Page = MakeVBox(WidgetTree, TEXT("SettingsPage"));
	AddFillV(Page, SettingsWidget, 1.0f, FMargin(kPagePadding, 8.0f, kPagePadding, kPagePadding));
	return Page;
}

// ---------------------------------------------------------------------------
// 刷新
// ---------------------------------------------------------------------------
void UConsoleRootWidget::NativeTick(const FGeometry& MyGeometry, float InDeltaTime)
{
	Super::NativeTick(MyGeometry, InDeltaTime);

	RefreshHeader();
	UpdateInput();
	ApplyGamepad();

	// 布局自检：子控件的缓存几何要等 Slate 真正跑过一轮布局才有值
	LayoutTimer += InDeltaTime;
	if (!bLayoutLogged && LayoutTimer >= 2.0f)
	{
		bLayoutLogged = true;
		const FVector2D RootSize = MyGeometry.GetLocalSize();
		const FVector2D ColumnSize = RootColumn ? RootColumn->GetCachedGeometry().GetLocalSize() : FVector2D::ZeroVector;
		const FVector2D SwitcherSize = PageSwitcher ? PageSwitcher->GetCachedGeometry().GetLocalSize() : FVector2D::ZeroVector;
		const FVector2D CardSize = Cards.Num() > 0 ? Cards[0]->GetCachedGeometry().GetLocalSize() : FVector2D::ZeroVector;
		UE_LOG(LogRtcConsole, Log, TEXT("布局尺寸：根=%.0fx%.0f 主列=%.0fx%.0f 页容器=%.0fx%.0f 卡片0=%.0fx%.0f"),
			RootSize.X, RootSize.Y, ColumnSize.X, ColumnSize.Y,
			SwitcherSize.X, SwitcherSize.Y, CardSize.X, CardSize.Y);
	}
	TickScreenshots();

	if (bFullscreenMonitor)
	{
		// 全屏中：刷新“当前全屏的那一路”（而不是跟随选中项，否则点别路全屏会被拉回选中项）
		StartFullscreenMonitor(FullscreenSlotIndex);
		return;
	}

	switch (CurrentPage)
	{
	case 0: RefreshMonitor(); break;
	case 1: RefreshDevices(); break;
	case 2: RefreshDiagnostics(); break;
	default: break;
	}
}

void UConsoleRootWidget::TickScreenshots()
{
	if (!bShotPending || LayoutTimer < 2.0f)
	{
		return;
	}

	// 每组两个阶段：先切页（最后一组进全屏监看），等 0.4 秒让 Slate 完成一次完整布局，
	// 再截图。同一帧里切页 + 截图会截到尚未布局的空页面。
	const int32 Step = ShotStep / 2;
	if (Step > 4)
	{
		return;
	}
	const float PhaseStart = 2.0f + Step * 1.0f;
	if (ShotStep % 2 == 0)
	{
		if (LayoutTimer >= PhaseStart)
		{
			if (Step < 4)
			{
				SwitchPage(Step);
			}
			else
			{
				StartFullscreenMonitor(0);
			}
			++ShotStep;
		}
		return;
	}
	if (LayoutTimer < PhaseStart + 0.4f)
	{
		return;
	}

	const FString Name = Step < 4
		? FString::Printf(TEXT("ConsolePage%d"), Step)
		: FString(TEXT("ConsoleFullscreen"));
	const FString ShotPath = FPaths::ConvertRelativePathToFull(
		FPaths::ProjectSavedDir() / FString::Printf(TEXT("Screenshots/%s.png"), *Name));
	FScreenshotRequest::RequestScreenshot(ShotPath, true, false);
	UE_LOG(LogRtcConsole, Log, TEXT("已请求截图（%s）：%s"), *Name, *ShotPath);
	++ShotStep;
}

void UConsoleRootWidget::RefreshHeader()
{
	URtcConsoleSubsystem* C = Console();
	if (C == nullptr)
	{
		return;
	}
	const ERtcServerState State = C->GetServerState();
	if (ServerStateText)
	{
		const FLinearColor Color = State == ERtcServerState::Logined ? ConsoleUi::Accent()
			: (State == ERtcServerState::Connecting || State == ERtcServerState::Reconnecting)
			? ConsoleUi::Warning() : ConsoleUi::Muted();
		ServerStateText->SetText(FText::FromString(ServerStateToText(State)));
		ServerStateText->SetColorAndOpacity(FSlateColor(Color));
	}
	for (int32 Index = 0; Index < PageButtonLabels.Num(); ++Index)
	{
		if (PageButtonLabels[Index] == nullptr || PageButtons[Index] == nullptr)
		{
			continue;
		}
		const bool bActive = CurrentPage == Index;
		PageButtonLabels[Index]->SetColorAndOpacity(FSlateColor(bActive ? ConsoleUi::Accent() : ConsoleUi::Muted()));
		PageButtons[Index]->SetBackgroundColor(bActive ? ConsoleUi::HeaderActive() : ConsoleUi::Surface());
	}
}

void UConsoleRootWidget::RefreshMonitor()
{
	URtcConsoleSubsystem* C = Console();
	if (C == nullptr)
	{
		return;
	}
	const TArray<FConsoleSlotView> Slots = C->BuildSlotViews();
	int32 Online = 0;
	for (const FConsoleSlotView& SlotView : Slots)
	{
		Online += SlotView.bOnline ? 1 : 0;
	}
	if (OnlineText)
	{
		OnlineText->SetText(FText::FromString(FString::Printf(TEXT("%d / 4 在线"), Online)));
	}
	for (int32 Index = 0; Index < Cards.Num(); ++Index)
	{
		if (Cards[Index] == nullptr || !Slots.IsValidIndex(Index))
		{
			continue;
		}
		const bool bSelected = Slots[Index].SessionId != 0 && Slots[Index].SessionId == C->GetViewedSession();
		Cards[Index]->Refresh(Slots[Index], Index, bSelected, C);
	}

	const bool bTakeover = C->IsTakeoverActive();
	const bool bReady = C->IsControlTargetReady();
	const int32 Target = C->GetControlTargetSession();
	const FConsoleFeedbackView Feedback = C->GetFeedback(Target);

	if (TakeoverText)
	{
		TakeoverText->SetText(FText::FromString(bTakeover ? TEXT("接管中") : TEXT("待命")));
		TakeoverText->SetColorAndOpacity(FSlateColor(bTakeover ? ConsoleUi::Ok() : ConsoleUi::Muted()));
	}
	if (LinkText)
	{
		LinkText->SetText(FText::FromString(bReady ? TEXT("就绪") : TEXT("未就绪")));
		LinkText->SetColorAndOpacity(FSlateColor(bReady ? ConsoleUi::Ok() : ConsoleUi::Danger()));
	}
	if (GearStateText)
	{
		GearStateText->SetText(FText::FromString(Feedback.bValid ? GearText(Feedback.Gear) : TEXT("-")));
	}
	if (WatchdogText)
	{
		const FString Value = !Feedback.bValid ? TEXT("等待反馈")
			: Feedback.bWatchdogStopped ? TEXT("已停止") : TEXT("正常");
		WatchdogText->SetText(FText::FromString(Value));
		WatchdogText->SetColorAndOpacity(FSlateColor(!Feedback.bValid ? ConsoleUi::Muted()
			: Feedback.bWatchdogStopped ? ConsoleUi::Danger() : ConsoleUi::Ok()));
	}
	if (FeedbackAgeText)
	{
		const FString Value = Feedback.UpdatedSeconds > 0.0
			? FString::Printf(TEXT("%d ms 前"),
				FMath::Max(0, FMath::RoundToInt((FPlatformTime::Seconds() - Feedback.UpdatedSeconds) * 1000.0)))
			: FString(TEXT("-"));
		FeedbackAgeText->SetText(FText::FromString(Value));
	}
	if (TargetText)
	{
		TargetText->SetText(FText::FromString(Target != 0
			? FString::Printf(TEXT("目标设备：%s (session %d)"), *C->GetDeviceLabel(Target), Target)
			: FString(TEXT("目标设备：未选择"))));
	}
	if (ThrottleBar)
	{
		ThrottleBar->SetPercent(C->GetThrottle());
	}
	if (ThrottleValueText)
	{
		ThrottleValueText->SetText(FText::FromString(FString::Printf(TEXT("%.2f"), C->GetThrottle())));
	}
	if (SteerBar)
	{
		SteerBar->SetPercent((C->GetSteeringNormalized() + 1.0f) * 0.5f);
	}
	if (SteerValueText)
	{
		SteerValueText->SetText(FText::FromString(FString::Printf(TEXT("%.0f°"), C->GetSteeringAngleDeg())));
	}
	if (DriveSeqText)
	{
		DriveSeqText->SetText(FText::FromString(FString::Printf(TEXT("seq %llu"),
			static_cast<unsigned long long>(C->GetLastDriveSeq()))));
	}
}

void UConsoleRootWidget::RefreshDevices()
{
	URtcConsoleSubsystem* C = Console();
	if (C == nullptr)
	{
		return;
	}
	if (RoomValueText)
	{
		RoomValueText->SetText(FText::FromString(FString::Printf(TEXT("房间  /  %s"), *C->GetSettings()->RoomId)));
	}
	if (RoomsText)
	{
		const TArray<FString>& Rooms = C->GetRooms();
		const FString Value = Rooms.IsValidIndex(C->GetSelectedRoomIndex())
			? Rooms[C->GetSelectedRoomIndex()] : FString(TEXT("（无）"));
		RoomsText->SetText(FText::FromString(Value));
	}
	if (MediaText)
	{
		MediaText->SetText(FText::FromString(FString::Printf(
			TEXT("视频源：%s    接收帧：%llu    音频帧：%llu    像素交错：%s    模拟端：%s"),
			*C->GetSettings()->VideoSource,
			static_cast<unsigned long long>(C->GetReceivedVideoFrames()),
			static_cast<unsigned long long>(C->GetReceivedAudioFrames()),
			C->IsPixelInterleave() ? TEXT("开") : TEXT("关"),
			C->IsMockTransport() ? TEXT("是") : TEXT("否"))));
	}
	if (FeedbackText)
	{
		const int32 Target = C->GetControlTargetSession();
		const FConsoleFeedbackView Feedback = C->GetFeedback(Target);
		const FString Age = Feedback.UpdatedSeconds > 0.0
			? FString::Printf(TEXT("%d ms 前"),
				FMath::Max(0, FMath::RoundToInt((FPlatformTime::Seconds() - Feedback.UpdatedSeconds) * 1000.0)))
			: FString(TEXT("-"));
		FeedbackText->SetText(FText::FromString(FString::Printf(
			TEXT("设备：%s\n控制链路：%s\n反馈序号：%s\n当前档位：%s\n驾驶指令序号：%s\n看门狗：%s\n最近更新：%s"),
			Target != 0 ? *C->GetDeviceLabel(Target) : TEXT("未选择"),
			C->IsControlTargetReady() ? TEXT("就绪") : TEXT("未就绪"),
			Feedback.bValid ? *FString::Printf(TEXT("%llu"), static_cast<unsigned long long>(Feedback.EnvelopeSeq)) : TEXT("等待反馈"),
			Feedback.bValid ? *GearText(Feedback.Gear) : TEXT("-"),
			Feedback.bValid ? *FString::Printf(TEXT("%llu"), static_cast<unsigned long long>(Feedback.LastDriveSeq)) : TEXT("-"),
			!Feedback.bValid ? TEXT("-") : Feedback.bWatchdogStopped ? TEXT("已停止") : TEXT("正常"),
			*Age)));
	}
	if (ThrottleText)
	{
		ThrottleText->SetText(FText::FromString(FString::Printf(TEXT("%.2f"), C->GetThrottle())));
	}
	if (ViewModeText)
	{
		const int32 Viewed = C->GetViewedSession();
		const bool bBinocular = Viewed == 0 ||
			C->GetViewMode(Viewed) == dozer::console::EViewMode::Binocular;
		FString Mode = bBinocular ? TEXT("双目") : TEXT("环视");
		if (C->IsPixelInterleave())
		{
			Mode += TEXT("（交错）");
		}
		ViewModeText->SetText(FText::FromString(Mode));
	}

	const TArray<FConsoleSlotView> Slots = C->BuildSlotViews();
	for (int32 Index = 0; Index < SlotButtonLabels.Num(); ++Index)
	{
		if (SlotButtonLabels[Index] == nullptr || !Slots.IsValidIndex(Index))
		{
			continue;
		}
		const FConsoleSlotView& SlotView = Slots[Index];
		SlotButtonLabels[Index]->SetText(FText::FromString(FString::Printf(TEXT("%02d  %s    %s    session %d"),
			Index + 1, *SlotView.DeviceId, *SlotView.StatusText, SlotView.SessionId)));
		const bool bSelected = SlotView.SessionId != 0 && SlotView.SessionId == C->GetViewedSession();
		SlotButtonLabels[Index]->SetColorAndOpacity(FSlateColor(bSelected ? ConsoleUi::Accent() : ConsoleUi::Text()));
		if (SlotButtons[Index])
		{
			SlotButtons[Index]->SetBackgroundColor(bSelected ? ConsoleUi::HeaderActive() : ConsoleUi::ButtonIdle());
		}
	}
}

void UConsoleRootWidget::RefreshDiagnostics()
{
	URtcConsoleSubsystem* C = Console();
	if (C == nullptr)
	{
		return;
	}
	TArray<FRtcNetStats> Stats;
	C->GetNetStats(Stats);
	FString Text = TEXT("源                 分辨率     码率       帧率   丢包   延迟     网络      解码\n");
	if (Stats.Num() == 0)
	{
		Text += TEXT("暂无统计（未加入房间或未收到码流）");
	}
	for (const FRtcNetStats& Stat : Stats)
	{
		Text += FString::Printf(TEXT("%s/%s    %ux%u    %llu kbps   %u     %u%%    %u ms    %.0f ms   %.0f ms\n"),
			*C->GetDeviceLabel(Stat.SessionId), UTF8_TO_TCHAR(Stat.SourceId.c_str()),
			Stat.Width, Stat.Height, static_cast<unsigned long long>(Stat.BitrateBps / 1000),
			Stat.Fps, Stat.LossRate, Stat.DelayMs, Stat.NetworkMs, Stat.DecodeMs);
	}
	if (bShowVideoDebug)
	{
		Text += FString::Printf(TEXT("\n接收视频帧：%llu\n当前房间：%s\n服务器：%s"),
			static_cast<unsigned long long>(C->GetReceivedVideoFrames()),
			*C->GetSettings()->RoomId, *C->GetSettings()->SignalingServer);
	}
	if (StatsText)
	{
		StatsText->SetText(FText::FromString(Text));
	}
	if (VideoDebugButtonText)
	{
		VideoDebugButtonText->SetText(FText::FromString(bShowVideoDebug ? TEXT("关闭视频调试") : TEXT("视频调试信息")));
	}
	RefreshLog();
}

void UConsoleRootWidget::RefreshLog()
{
	URtcConsoleSubsystem* C = Console();
	if (C == nullptr || LogScroll == nullptr)
	{
		return;
	}
	const TArray<FString>& Log = C->GetLog();
	if (Log.Num() == LastLogCount)
	{
		return;
	}
	LastLogCount = Log.Num();

	LogScroll->ClearChildren();
	const int32 MaxLines = 40;
	const int32 Start = FMath::Max(0, Log.Num() - MaxLines);
	for (int32 Index = Start; Index < Log.Num(); ++Index)
	{
		UTextBlock* Line = ConsoleUi::MakeText(WidgetTree, Log[Index], 10,
			Index == Log.Num() - 1 ? ConsoleUi::Text() : ConsoleUi::Muted());
		LogScroll->AddChild(Line);
	}
	LogScroll->ScrollToEnd();
}

void UConsoleRootWidget::AppendLogLine(const FString& Line)
{
	(void)Line;
	LastLogCount = -1;
}

// ---------------------------------------------------------------------------
// 全屏
// ---------------------------------------------------------------------------
void UConsoleRootWidget::StartFullscreenMonitor(int32 SlotIndex)
{
	URtcConsoleSubsystem* C = Console();
	if (C == nullptr || FullscreenCard == nullptr)
	{
		return;
	}
	const TArray<FConsoleSlotView> Slots = C->BuildSlotViews();

	int32 Index = SlotIndex;
	if (Index < 0)
	{
		// -1 表示“跟随当前选择”
		const int32 Viewed = C->GetViewedSession();
		for (int32 Candidate = 0; Candidate < Slots.Num(); ++Candidate)
		{
			if (Slots[Candidate].SessionId != 0 && Slots[Candidate].SessionId == Viewed)
			{
				Index = Candidate;
				break;
			}
		}
		if (Index < 0)
		{
			for (int32 Candidate = 0; Candidate < Slots.Num(); ++Candidate)
			{
				if (Slots[Candidate].bOnline)
				{
					Index = Candidate;
					break;
				}
			}
		}
	}
	if (Index < 0 || !Slots.IsValidIndex(Index))
	{
		return;
	}

	FullscreenSlotIndex = Index;
	bFullscreenMonitor = true;
	if (FullscreenOverlay)
	{
		FullscreenOverlay->SetVisibility(ESlateVisibility::Visible);
	}
	const bool bSelected = Slots[Index].SessionId != 0 && Slots[Index].SessionId == C->GetViewedSession();
	FullscreenCard->Refresh(Slots[Index], Index, bSelected, C);
}

void UConsoleRootWidget::StopFullscreenMonitor()
{
	bFullscreenMonitor = false;
	FullscreenSlotIndex = INDEX_NONE;
	if (FullscreenOverlay)
	{
		FullscreenOverlay->SetVisibility(ESlateVisibility::Collapsed);
	}
}

// ---------------------------------------------------------------------------
// 交互
// ---------------------------------------------------------------------------
void UConsoleRootWidget::SwitchPage(int32 NewPage)
{
	URtcConsoleSubsystem* C = Console();
	if (C == nullptr)
	{
		return;
	}
	if (CurrentPage == 0 && NewPage != 0 && C->IsTakeoverActive())
	{
		C->EndTakeover(true);
	}
	bFullscreenMonitor = false;
	FullscreenSlotIndex = INDEX_NONE;
	if (FullscreenOverlay)
	{
		FullscreenOverlay->SetVisibility(ESlateVisibility::Collapsed);
	}
	CurrentPage = FMath::Clamp(NewPage, 0, 3);
	if (PageSwitcher && PageSwitcher->GetChildrenCount() > 0)
	{
		PageSwitcher->SetActiveWidgetIndex(FMath::Min(CurrentPage, PageSwitcher->GetChildrenCount() - 1));
	}
	if (CurrentPage == 2)
	{
		LastLogCount = -1; // 强制重建日志
	}
}

void UConsoleRootWidget::HandlePage1Clicked() { SwitchPage(0); }
void UConsoleRootWidget::HandlePage2Clicked() { SwitchPage(1); }
void UConsoleRootWidget::HandlePage3Clicked() { SwitchPage(2); }
void UConsoleRootWidget::HandlePage4Clicked() { SwitchPage(3); }

void UConsoleRootWidget::HandleMonitorFullscreenClicked()
{
	StartFullscreenMonitor(-1);
}

void UConsoleRootWidget::HandleCardAction(int32 SlotIndex, bool bFullscreen)
{
	URtcConsoleSubsystem* C = Console();
	if (C == nullptr)
	{
		return;
	}
	if (bFullscreen)
	{
		// 点击某一路卡片的“全屏”：先把选择切到该路，再全屏该路。
		if (bFullscreenMonitor && FullscreenSlotIndex == SlotIndex)
		{
			StopFullscreenMonitor();
		}
		else
		{
			C->SelectSlotForFullscreen(SlotIndex);
			StartFullscreenMonitor(SlotIndex);
			C->AppendLog(FString::Printf(TEXT("全屏监看：第 %d 路画面"), SlotIndex + 1));
		}
		return;
	}
	C->SelectSlot(SlotIndex);
}

void UConsoleRootWidget::HandleOpenRoomClicked() { if (URtcConsoleSubsystem* C = Console()) { C->RequestOpenRoom(); } }
void UConsoleRootWidget::HandleCloseRoomClicked() { if (URtcConsoleSubsystem* C = Console()) { C->RequestCloseRoom(); } }
void UConsoleRootWidget::HandleQueryRoomsClicked() { if (URtcConsoleSubsystem* C = Console()) { C->RequestQueryRooms(); } }
void UConsoleRootWidget::HandleJoinRoomClicked() { if (URtcConsoleSubsystem* C = Console()) { C->RequestJoinRoom(); } }
void UConsoleRootWidget::HandleLeaveRoomClicked() { if (URtcConsoleSubsystem* C = Console()) { C->RequestLeaveRoom(); } }

void UConsoleRootWidget::HandlePrevRoomClicked()
{
	URtcConsoleSubsystem* C = Console();
	if (C == nullptr)
	{
		return;
	}
	const int32 Count = C->GetRooms().Num();
	if (Count > 0)
	{
		C->SetSelectedRoomIndex((C->GetSelectedRoomIndex() + 1) % Count);
	}
	else
	{
		C->RequestQueryRooms();
	}
}

void UConsoleRootWidget::HandleTakeoverClicked() { if (URtcConsoleSubsystem* C = Console()) { C->BeginTakeover(); } }
void UConsoleRootWidget::HandleReleaseTakeoverClicked() { if (URtcConsoleSubsystem* C = Console()) { C->EndTakeover(false); } }
void UConsoleRootWidget::HandleEmergencyStopClicked() { if (URtcConsoleSubsystem* C = Console()) { C->EndTakeover(true); } }
void UConsoleRootWidget::HandleGearForwardClicked() { if (URtcConsoleSubsystem* C = Console()) { C->RequestGear(EGear::Forward); } }
void UConsoleRootWidget::HandleGearNeutralClicked() { if (URtcConsoleSubsystem* C = Console()) { C->RequestGear(EGear::Neutral); } }
void UConsoleRootWidget::HandleGearReverseClicked() { if (URtcConsoleSubsystem* C = Console()) { C->RequestGear(EGear::Reverse); } }
void UConsoleRootWidget::HandleThrottleUpClicked() { if (URtcConsoleSubsystem* C = Console()) { C->AdjustThrottle(dozer::console::kVehicleThrottleStep); } }
void UConsoleRootWidget::HandleThrottleDownClicked() { if (URtcConsoleSubsystem* C = Console()) { C->AdjustThrottle(-dozer::console::kVehicleThrottleStep); } }
void UConsoleRootWidget::HandleToggleViewClicked() { if (URtcConsoleSubsystem* C = Console()) { C->ToggleViewMode(); } }
void UConsoleRootWidget::HandleSelectSlot0Clicked() { if (URtcConsoleSubsystem* C = Console()) { C->SelectSlot(0); } }
void UConsoleRootWidget::HandleSelectSlot1Clicked() { if (URtcConsoleSubsystem* C = Console()) { C->SelectSlot(1); } }
void UConsoleRootWidget::HandleSelectSlot2Clicked() { if (URtcConsoleSubsystem* C = Console()) { C->SelectSlot(2); } }
void UConsoleRootWidget::HandleSelectSlot3Clicked() { if (URtcConsoleSubsystem* C = Console()) { C->SelectSlot(3); } }

void UConsoleRootWidget::HandleVideoDebugClicked()
{
	bShowVideoDebug = !bShowVideoDebug;
}

// ---------------------------------------------------------------------------
// 键盘 / 手柄
// ---------------------------------------------------------------------------
FReply UConsoleRootWidget::NativeOnKeyDown(const FGeometry& InGeometry, const FKeyEvent& InKeyEvent)
{
	DownKeys.Add(InKeyEvent.GetKey());
	if (!InKeyEvent.IsRepeat())
	{
		HandleHotkey(InKeyEvent);
	}
	return FReply::Handled();
}

FReply UConsoleRootWidget::NativeOnKeyUp(const FGeometry& InGeometry, const FKeyEvent& InKeyEvent)
{
	DownKeys.Remove(InKeyEvent.GetKey());
	return FReply::Handled();
}

void UConsoleRootWidget::NativeOnFocusLost(const FFocusEvent& InFocusEvent)
{
	DownKeys.Reset();
	Super::NativeOnFocusLost(InFocusEvent);
}

FKey UConsoleRootWidget::KeyFor(const TCHAR* ActionName) const
{
	const FString Name(ActionName);
	if (Name == TEXT("toggle_view")) return EKeys::S;
	if (Name == TEXT("toggle_interleave")) return EKeys::I;
	if (Name == TEXT("select_1")) return EKeys::One;
	if (Name == TEXT("select_2")) return EKeys::Two;
	if (Name == TEXT("select_3")) return EKeys::Three;
	if (Name == TEXT("select_4")) return EKeys::Four;
	if (Name == TEXT("takeover")) return EKeys::C;
	if (Name == TEXT("release_takeover")) return EKeys::Q;
	if (Name == TEXT("brake_takeover")) return EKeys::B;
	if (Name == TEXT("stop_and_release")) return EKeys::X;
	if (Name == TEXT("gear_forward")) return EKeys::D;
	if (Name == TEXT("gear_neutral")) return EKeys::N;
	if (Name == TEXT("gear_reverse")) return EKeys::R;
	if (Name == TEXT("throttle_up")) return EKeys::Equals;
	if (Name == TEXT("throttle_down")) return EKeys::Hyphen;
	if (Name == TEXT("forward")) return EKeys::Up;
	if (Name == TEXT("reverse")) return EKeys::Down;
	if (Name == TEXT("left")) return EKeys::Left;
	if (Name == TEXT("right")) return EKeys::Right;
	if (Name == TEXT("emergency_stop")) return EKeys::SpaceBar;
	if (Name == TEXT("escape")) return EKeys::Escape;
	return EKeys::Invalid;
}

void UConsoleRootWidget::HandleHotkey(const FKeyEvent& InKeyEvent)
{
	URtcConsoleSubsystem* C = Console();
	if (C == nullptr)
	{
		return;
	}
	const FKey Key = InKeyEvent.GetKey();

	if (Key == KeyFor(TEXT("escape")))
	{
		StopFullscreenMonitor();
		return;
	}
	if (Key == KeyFor(TEXT("toggle_view")))
	{
		C->ToggleViewMode();
		return;
	}
	if (Key == KeyFor(TEXT("toggle_interleave")))
	{
		C->TogglePixelInterleave();
		return;
	}
	if (Key == KeyFor(TEXT("select_1"))) { C->SelectSlot(0); return; }
	if (Key == KeyFor(TEXT("select_2"))) { C->SelectSlot(1); return; }
	if (Key == KeyFor(TEXT("select_3"))) { C->SelectSlot(2); return; }
	if (Key == KeyFor(TEXT("select_4"))) { C->SelectSlot(3); return; }
	if (Key == KeyFor(TEXT("release_takeover"))) { C->EndTakeover(false); return; }
	if (Key == KeyFor(TEXT("stop_and_release"))) { C->EndTakeover(true); return; }
	if (Key == KeyFor(TEXT("takeover"))) { C->BeginTakeover(); return; }
	if (Key == KeyFor(TEXT("brake_takeover")))
	{
		if (!C->IsTakeoverActive())
		{
			C->BeginTakeover();
		}
		return;
	}
	if (!C->IsTakeoverActive())
	{
		return;
	}
	if (Key == KeyFor(TEXT("gear_forward"))) { C->RequestGear(EGear::Forward); }
	else if (Key == KeyFor(TEXT("gear_neutral"))) { C->RequestGear(EGear::Neutral); }
	else if (Key == KeyFor(TEXT("gear_reverse"))) { C->RequestGear(EGear::Reverse); }
	else if (Key == KeyFor(TEXT("throttle_up"))) { C->AdjustThrottle(dozer::console::kVehicleThrottleStep); }
	else if (Key == KeyFor(TEXT("throttle_down"))) { C->AdjustThrottle(-dozer::console::kVehicleThrottleStep); }
}

void UConsoleRootWidget::UpdateInput()
{
	URtcConsoleSubsystem* C = Console();
	if (C == nullptr)
	{
		return;
	}
	FConsoleControlInput Input;
	if (C->IsTakeoverActive())
	{
		Input.bForward = DownKeys.Contains(EKeys::Up);
		Input.bReverse = DownKeys.Contains(EKeys::Down);
		Input.bLeft = DownKeys.Contains(EKeys::Left);
		Input.bRight = DownKeys.Contains(EKeys::Right);
		Input.bEmergencyStop = DownKeys.Contains(EKeys::SpaceBar) || DownKeys.Contains(EKeys::B);
		Input.bActive = Input.bForward || Input.bReverse || Input.bLeft || Input.bRight || Input.bEmergencyStop;
	}
	C->SetKeyboardInput(Input);
}

void UConsoleRootWidget::ApplyGamepad()
{
	URtcConsoleSubsystem* C = Console();
	APlayerController* PC = GetOwningPlayer();
	if (C == nullptr || PC == nullptr)
	{
		return;
	}

	FConsoleControlInput Input;
	if (!C->IsTakeoverActive())
	{
		C->SetGamepadInput(Input);
		return;
	}

	const bool bDpadUp = PC->IsInputKeyDown(EKeys::Gamepad_DPad_Up);
	const bool bDpadDown = PC->IsInputKeyDown(EKeys::Gamepad_DPad_Down);
	const bool bDpadLeft = PC->IsInputKeyDown(EKeys::Gamepad_DPad_Left);
	const bool bDpadRight = PC->IsInputKeyDown(EKeys::Gamepad_DPad_Right);
	const bool bBrake = PC->IsInputKeyDown(EKeys::Gamepad_LeftShoulder) ||
		PC->IsInputKeyDown(EKeys::Gamepad_RightShoulder);
	const float Rotation = PC->GetInputAnalogKeyState(EKeys::Gamepad_RightX);
	const float TriggerUp = PC->GetInputAnalogKeyState(EKeys::Gamepad_RightTriggerAxis);
	const float TriggerDown = PC->GetInputAnalogKeyState(EKeys::Gamepad_LeftTriggerAxis);
	const double Now = FPlatformTime::Seconds();

	if (TriggerUp > 0.45f && Now - LastGamepadThrottleSeconds >= 0.16)
	{
		LastGamepadThrottleSeconds = Now;
		C->AdjustThrottle(dozer::console::kVehicleThrottleStep);
	}
	if (TriggerDown > 0.45f && Now - LastGamepadThrottleSeconds >= 0.16)
	{
		LastGamepadThrottleSeconds = Now;
		C->AdjustThrottle(-dozer::console::kVehicleThrottleStep);
	}

	const bool bLateralLeft = bDpadLeft && !bDpadRight;
	const bool bLateralRight = bDpadRight && !bDpadLeft;
	if (bLateralLeft || bLateralRight)
	{
		if (Now - LastLateralSentSeconds >= 0.1)
		{
			LastLateralSentSeconds = Now;
			C->SendDogAction(bLateralLeft ? EDogActionType::LateralLeft : EDogActionType::LateralRight,
				C->GetThrottle(), false);
		}
	}
	else if (LastLateralSentSeconds >= 0.0)
	{
		LastLateralSentSeconds = -1.0;
		C->SendDogAction(EDogActionType::LateralStop, 0.0f, false);
	}

	Input.bForward = bDpadUp && !bDpadDown;
	Input.bReverse = bDpadDown && !bDpadUp;
	Input.bLeft = Rotation < -0.25f;
	Input.bRight = Rotation > 0.25f;
	Input.bEmergencyStop = bBrake;
	Input.bActive = Input.bForward || Input.bReverse || Input.bLeft || Input.bRight || Input.bEmergencyStop;
	C->SetGamepadInput(Input);
}
