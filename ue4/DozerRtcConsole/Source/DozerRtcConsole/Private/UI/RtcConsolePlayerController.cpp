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

void ARtcConsolePlayerController::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	if (ConsoleWidget)
	{
		ConsoleWidget->RemoveFromParent();
		ConsoleWidget = nullptr;
	}

	Super::EndPlay(EndPlayReason);
}
