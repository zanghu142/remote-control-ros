// Copyright (c) 2026.
// 用 UMG 承载界面：CreateWidget + AddToViewport，样式与布局交给 UConsoleRootWidget 蓝图子类。
// 对应原程序的 SDL3 + ImGui 初始化与主循环（main.cpp::Run）。
#pragma once

#include "CoreMinimal.h"
#include "GameFramework/PlayerController.h"
#include "RtcConsolePlayerController.generated.h"

class UConsoleRootWidget;

UCLASS()
class DOZERRTCCONSOLE_API ARtcConsolePlayerController : public APlayerController
{
	GENERATED_BODY()

public:
	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void PlayerTick(float DeltaTime) override;

	// 换成自己的 WBP_ConsoleRoot 蓝图即可整体替换界面
	UPROPERTY(EditDefaultsOnly, BlueprintReadWrite, Category = "Console|UI")
	TSubclassOf<UConsoleRootWidget> ConsoleWidgetClass;

	UFUNCTION(BlueprintPure, Category = "Console|UI")
	UConsoleRootWidget* GetConsoleWidget() const { return ConsoleWidget; }

private:
	UPROPERTY(Transient)
	UConsoleRootWidget* ConsoleWidget = nullptr;
};
