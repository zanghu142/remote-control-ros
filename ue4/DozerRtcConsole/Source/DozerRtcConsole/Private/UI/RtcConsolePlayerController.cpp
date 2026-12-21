// Copyright (c) 2026.
#include "UI/RtcConsolePlayerController.h"

#include "Blueprint/UserWidget.h"
#include "UI/ConsoleRootWidget.h"

void ARtcConsolePlayerController::BeginPlay()
{
	Super::BeginPlay();

	if (!IsLocalController())
	{
		return;
	}

	UClass* WidgetClass = ConsoleWidgetClass ? ConsoleWidgetClass.Get() : UConsoleRootWidget::StaticClass();
	ConsoleWidget = CreateWidget<UConsoleRootWidget>(this, WidgetClass);
	if (ConsoleWidget == nullptr)
	{
		return;
	}

	ConsoleWidget->AddToViewport(10);

	bShowMouseCursor = true;
	FInputModeGameAndUI InputMode;
	InputMode.SetWidgetToFocus(ConsoleWidget->TakeWidget());
	InputMode.SetHideCursorDuringCapture(false);
	SetInputMode(InputMode);

	// UMG 键盘事件需要控件拿到焦点
	ConsoleWidget->SetKeyboardFocus();
}

void ARtcConsolePlayerController::PlayerTick(float DeltaTime)
{
	Super::PlayerTick(DeltaTime);

	// 键盘焦点会被“点击画面/视口”等操作抢走，导致之后按键无人接收。
	// 只要当前没有控件（或它的子控件，例如输入框）持有焦点，就把焦点回落到控制台根控件，
	// 这样点一下画面后热键依然有效，同时不会打断正在输入的文字框。
	if (ConsoleWidget != nullptr && IsLocalController()
		&& !ConsoleWidget->HasAnyUserFocus() && !ConsoleWidget->HasFocusedDescendants())
	{
		ConsoleWidget->SetKeyboardFocus();
	}
}

void ARtcConsolePlayerController::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	if (ConsoleWidget)
	{
		ConsoleWidget->RemoveFromParent();
		ConsoleWidget = nullptr;
	}

	Super::EndPlay(EndPlayReason);
}
