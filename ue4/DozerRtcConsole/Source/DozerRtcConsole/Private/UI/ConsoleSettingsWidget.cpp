// Copyright (c) 2026.
#include "UI/ConsoleSettingsWidget.h"

#include "Blueprint/WidgetTree.h"
#include "Components/Border.h"
#include "Components/Button.h"
#include "Components/CheckBox.h"
#include "Components/EditableTextBox.h"
#include "Components/HorizontalBox.h"
#include "Components/HorizontalBoxSlot.h"
#include "Components/ScrollBox.h"
#include "Components/SizeBox.h"
#include "Components/SpinBox.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Components/VerticalBoxSlot.h"
#include "Console/RtcConsoleSettings.h"
#include "Console/RtcConsoleSubsystem.h"
#include "Engine/GameInstance.h"
#include "UI/ConsoleUiStyle.h"

namespace
{
	USizeBox* WrapWidth(UWidgetTree* Tree, UWidget* Content, float Width)
	{
		USizeBox* Box = Tree->ConstructWidget<USizeBox>(USizeBox::StaticClass());
		Box->SetWidthOverride(Width);
		Box->AddChild(Content);
		return Box;
	}

	USizeBox* WrapHeight(UWidgetTree* Tree, UWidget* Content, float Height)
	{
		USizeBox* Box = Tree->ConstructWidget<USizeBox>(USizeBox::StaticClass());
		Box->SetHeightOverride(Height);
		Box->AddChild(Content);
		return Box;
	}
}

TSharedRef<SWidget> UConsoleSettingsWidget::RebuildWidget()
{
	if (!bTreeBuilt)
	{
		bTreeBuilt = true;
		if (WidgetTree == nullptr || WidgetTree->RootWidget == nullptr || RoomBox == nullptr)
		{
			BuildDefaultTree();
		}
	}
	return Super::RebuildWidget();
}

void UConsoleSettingsWidget::NativeConstruct()
{
	Super::NativeConstruct();
	FillFromSettings();
}

void UConsoleSettingsWidget::BuildDefaultTree()
{
	if (!WidgetTree)
	{
		return;
	}

	UBorder* Root = Cast<UBorder>(WidgetTree->RootWidget);
	if (Root == nullptr)
	{
		Root = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass(), TEXT("SettingsRoot"));
		Root->SetBrushColor(ConsoleUi::Surface());
		Root->SetPadding(FMargin(18.0f, 16.0f));
		WidgetTree->RootWidget = Root;
	}

	UVerticalBox* Column = WidgetTree->ConstructWidget<UVerticalBox>(UVerticalBox::StaticClass(), TEXT("SettingsColumn"));

	// 表单不跟着窗口拉满：固定一个可读宽度，靠左，右侧留白。
	// 这样 1600 以上的宽度下输入框仍是正常长度。
	UHorizontalBox* FormRow = WidgetTree->ConstructWidget<UHorizontalBox>(UHorizontalBox::StaticClass(), TEXT("SettingsFormRow"));
	if (UHorizontalBoxSlot* FormSlot = FormRow->AddChildToHorizontalBox(WrapWidth(WidgetTree, Column, 720.0f)))
	{
		FormSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
		FormSlot->SetVerticalAlignment(VAlign_Top);
	}
	if (UHorizontalBoxSlot* SpacerSlot = FormRow->AddChildToHorizontalBox(
		WidgetTree->ConstructWidget<USizeBox>(USizeBox::StaticClass())))
	{
		SpacerSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
		SpacerSlot->SetVerticalAlignment(VAlign_Fill);
	}
	Root->AddChild(FormRow);

	auto AddRow = [this, Column](UWidget* Content, float TopPadding)
	{
		if (UVerticalBoxSlot* RowSlot = Column->AddChildToVerticalBox(Content))
		{
			RowSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
			RowSlot->SetPadding(FMargin(0.0f, TopPadding, 0.0f, 0.0f));
		}
	};

	auto MakeRow = [this](const FString& Label, UWidget* Value) -> UWidget*
	{
		UHorizontalBox* Row = WidgetTree->ConstructWidget<UHorizontalBox>(UHorizontalBox::StaticClass());
		UTextBlock* LabelText = ConsoleUi::MakeText(WidgetTree, Label, 11, ConsoleUi::Muted());
		if (UHorizontalBoxSlot* LabelSlot = Row->AddChildToHorizontalBox(LabelText))
		{
			LabelSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
			LabelSlot->SetPadding(FMargin(0.0f, 0.0f, 12.0f, 0.0f));
			LabelSlot->SetVerticalAlignment(VAlign_Center);
		}
		if (UHorizontalBoxSlot* ValueSlot = Row->AddChildToHorizontalBox(WrapHeight(WidgetTree, Value, 26.0f)))
		{
			ValueSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
			ValueSlot->SetVerticalAlignment(VAlign_Center);
		}
		return Row;
	};

	AddRow(ConsoleUi::MakeText(WidgetTree, TEXT("设置"), 16, ConsoleUi::Text()), 0.0f);
	AddRow(ConsoleUi::MakeText(WidgetTree,
		TEXT("对应 rtc.cfg / console.cfg，保存后写入 Config/DefaultGame.ini 并重建传输层"), 11,
		ConsoleUi::Muted()), 4.0f);

	if (RoomBox == nullptr)
	{
		RoomBox = WidgetTree->ConstructWidget<UEditableTextBox>(UEditableTextBox::StaticClass(), TEXT("RoomBox"));
		RoomBox->OnTextCommitted.AddDynamic(this, &UConsoleSettingsWidget::HandleRoomCommitted);
	}
	AddRow(MakeRow(TEXT("房间名"), RoomBox), 12.0f);

	if (SlotsBox == nullptr)
	{
		SlotsBox = WidgetTree->ConstructWidget<UEditableTextBox>(UEditableTextBox::StaticClass(), TEXT("SlotsBox"));
		SlotsBox->OnTextCommitted.AddDynamic(this, &UConsoleSettingsWidget::HandleSlotsCommitted);
	}
	AddRow(MakeRow(TEXT("设备槽位（逗号分隔）"), SlotsBox), 10.0f);

	if (ApiServerBox == nullptr)
	{
		ApiServerBox = WidgetTree->ConstructWidget<UEditableTextBox>(UEditableTextBox::StaticClass(), TEXT("ApiServerBox"));
		ApiServerBox->OnTextCommitted.AddDynamic(this, &UConsoleSettingsWidget::HandleApiCommitted);
	}
	AddRow(MakeRow(TEXT("API 服务器"), ApiServerBox), 10.0f);

	if (SignalingBox == nullptr)
	{
		SignalingBox = WidgetTree->ConstructWidget<UEditableTextBox>(UEditableTextBox::StaticClass(), TEXT("SignalingBox"));
		SignalingBox->OnTextCommitted.AddDynamic(this, &UConsoleSettingsWidget::HandleSignalingCommitted);
	}
	AddRow(MakeRow(TEXT("信令服务器"), SignalingBox), 10.0f);

	if (SteeringRangeSpin == nullptr)
	{
		SteeringRangeSpin = WidgetTree->ConstructWidget<USpinBox>(USpinBox::StaticClass(), TEXT("SteeringRangeSpin"));
		SteeringRangeSpin->SetMinValue(90.0f);
		SteeringRangeSpin->SetMaxValue(1440.0f);
		SteeringRangeSpin->OnValueCommitted.AddDynamic(this, &UConsoleSettingsWidget::HandleRangeCommitted);
	}
	AddRow(MakeRow(TEXT("方向盘行程（度）"), SteeringRangeSpin), 10.0f);

	if (LanCheck == nullptr)
	{
		LanCheck = WidgetTree->ConstructWidget<UCheckBox>(UCheckBox::StaticClass(), TEXT("LanCheck"));
		LanCheck->OnCheckStateChanged.AddDynamic(this, &UConsoleSettingsWidget::HandleLanChanged);
	}
	if (MockCheck == nullptr)
	{
		MockCheck = WidgetTree->ConstructWidget<UCheckBox>(UCheckBox::StaticClass(), TEXT("MockCheck"));
		MockCheck->OnCheckStateChanged.AddDynamic(this, &UConsoleSettingsWidget::HandleMockChanged);
	}
	UHorizontalBox* CheckRow = WidgetTree->ConstructWidget<UHorizontalBox>(UHorizontalBox::StaticClass());
	if (UHorizontalBoxSlot* LanSlot = CheckRow->AddChildToHorizontalBox(LanCheck))
	{
		LanSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
		LanSlot->SetVerticalAlignment(VAlign_Center);
	}
	if (UHorizontalBoxSlot* LanTextSlot = CheckRow->AddChildToHorizontalBox(
		ConsoleUi::MakeText(WidgetTree, TEXT("局域网模式"), 11, ConsoleUi::Muted())))
	{
		LanTextSlot->SetPadding(FMargin(6.0f, 0.0f, 24.0f, 0.0f));
		LanTextSlot->SetVerticalAlignment(VAlign_Center);
	}
	if (UHorizontalBoxSlot* MockSlot = CheckRow->AddChildToHorizontalBox(MockCheck))
	{
		MockSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
		MockSlot->SetVerticalAlignment(VAlign_Center);
	}
	if (UHorizontalBoxSlot* MockTextSlot = CheckRow->AddChildToHorizontalBox(
		ConsoleUi::MakeText(WidgetTree, TEXT("使用内置模拟端"), 11, ConsoleUi::Muted())))
	{
		MockTextSlot->SetPadding(FMargin(6.0f, 0.0f, 0.0f, 0.0f));
		MockTextSlot->SetVerticalAlignment(VAlign_Center);
	}
	AddRow(CheckRow, 14.0f);

	if (ApplyButton == nullptr)
	{
		ApplyButton = ConsoleUi::MakeButton(WidgetTree, TEXT("保存并应用"), ConsoleUi::ButtonPrimary(), nullptr, 12);
		ApplyButton->OnClicked.AddDynamic(this, &UConsoleSettingsWidget::HandleApplyClicked);
	}
	UHorizontalBox* ApplyRow = WidgetTree->ConstructWidget<UHorizontalBox>(UHorizontalBox::StaticClass());
	if (UHorizontalBoxSlot* ApplySlot = ApplyRow->AddChildToHorizontalBox(ApplyButton))
	{
		ApplySlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
	}
	if (UHorizontalBoxSlot* HintSlot = ApplyRow->AddChildToHorizontalBox(ConsoleUi::MakeText(WidgetTree,
		TEXT("修改设备槽位或服务器地址会重建会话，接管会被中断"), 11, ConsoleUi::Muted())))
	{
		HintSlot->SetPadding(FMargin(12.0f, 0.0f, 0.0f, 0.0f));
		HintSlot->SetVerticalAlignment(VAlign_Center);
	}
	AddRow(ApplyRow, 20.0f);
}

void UConsoleSettingsWidget::FillFromSettings()
{
	const URtcConsoleSettings* Settings = GetDefault<URtcConsoleSettings>();
	if (Settings == nullptr)
	{
		return;
	}
	if (RoomBox) { RoomBox->SetText(FText::FromString(Settings->RoomId)); }
	if (SlotsBox) { SlotsBox->SetText(FText::FromString(FString::Join(Settings->DeviceSlots, TEXT(",")))); }
	if (ApiServerBox) { ApiServerBox->SetText(FText::FromString(Settings->ApiServer)); }
	if (SignalingBox) { SignalingBox->SetText(FText::FromString(Settings->SignalingServer)); }
	if (SteeringRangeSpin) { SteeringRangeSpin->SetValue(Settings->SteeringWheelRangeDeg); }
	if (LanCheck) { LanCheck->SetIsChecked(Settings->bLan); }
	if (MockCheck) { MockCheck->SetIsChecked(Settings->bUseMockTransport); }
}

void UConsoleSettingsWidget::HandleRoomCommitted(const FText& Text, ETextCommit::Type CommitType)
{
	GetMutableDefault<URtcConsoleSettings>()->RoomId = Text.ToString();
}

void UConsoleSettingsWidget::HandleSlotsCommitted(const FText& Text, ETextCommit::Type CommitType)
{
	TArray<FString> Parts;
	Text.ToString().ParseIntoArray(Parts, TEXT(","), true);
	URtcConsoleSettings* Settings = GetMutableDefault<URtcConsoleSettings>();
	Settings->DeviceSlots.SetNum(4);
	for (int32 Index = 0; Index < 4; ++Index)
	{
		Settings->DeviceSlots[Index] = Parts.IsValidIndex(Index) ? Parts[Index].TrimStartAndEnd() : FString();
	}
	Settings->NormalizeSlots();
}

void UConsoleSettingsWidget::HandleApiCommitted(const FText& Text, ETextCommit::Type CommitType)
{
	GetMutableDefault<URtcConsoleSettings>()->ApiServer = Text.ToString();
}

void UConsoleSettingsWidget::HandleSignalingCommitted(const FText& Text, ETextCommit::Type CommitType)
{
	GetMutableDefault<URtcConsoleSettings>()->SignalingServer = Text.ToString();
}

void UConsoleSettingsWidget::HandleRangeCommitted(float Value, ETextCommit::Type CommitType)
{
	GetMutableDefault<URtcConsoleSettings>()->SteeringWheelRangeDeg = Value;
}

void UConsoleSettingsWidget::HandleLanChanged(bool bChecked)
{
	GetMutableDefault<URtcConsoleSettings>()->bLan = bChecked;
}

void UConsoleSettingsWidget::HandleMockChanged(bool bChecked)
{
	GetMutableDefault<URtcConsoleSettings>()->bUseMockTransport = bChecked;
}

void UConsoleSettingsWidget::HandleApplyClicked()
{
	UGameInstance* GameInstance = GetGameInstance();
	URtcConsoleSubsystem* Console = GameInstance
		? GameInstance->GetSubsystem<URtcConsoleSubsystem>() : nullptr;
	if (Console)
	{
		Console->ApplySettings();
	}
	FillFromSettings();
}
