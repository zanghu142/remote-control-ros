// Copyright (c) 2026.
// 设置页：直接编辑 UDeveloperSettings 的字段并保存到 DefaultGame.ini。
// 对应原来的 rtc.cfg / console.cfg，全部是标准 UMG 输入控件，可在蓝图里重排。
#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "ConsoleSettingsWidget.generated.h"

class UButton;
class UCheckBox;
class UEditableTextBox;
class USpinBox;

UCLASS()
class DOZERRTCCONSOLE_API UConsoleSettingsWidget : public UUserWidget
{
	GENERATED_BODY()

protected:
	virtual TSharedRef<SWidget> RebuildWidget() override;
	virtual void NativeConstruct() override;

	UFUNCTION() void HandleRoomCommitted(const FText& Text, ETextCommit::Type CommitType);
	UFUNCTION() void HandleSlotsCommitted(const FText& Text, ETextCommit::Type CommitType);
	UFUNCTION() void HandleApiCommitted(const FText& Text, ETextCommit::Type CommitType);
	UFUNCTION() void HandleSignalingCommitted(const FText& Text, ETextCommit::Type CommitType);
	UFUNCTION() void HandleRangeCommitted(float Value, ETextCommit::Type CommitType);
	UFUNCTION() void HandleLanChanged(bool bChecked);
	UFUNCTION() void HandleMockChanged(bool bChecked);
	UFUNCTION() void HandleApplyClicked();

	// 蓝图可绑定同名控件来替换默认布局
	UPROPERTY(meta = (BindWidgetOptional)) UEditableTextBox* RoomBox;
	UPROPERTY(meta = (BindWidgetOptional)) UEditableTextBox* SlotsBox;
	UPROPERTY(meta = (BindWidgetOptional)) UEditableTextBox* ApiServerBox;
	UPROPERTY(meta = (BindWidgetOptional)) UEditableTextBox* SignalingBox;
	UPROPERTY(meta = (BindWidgetOptional)) USpinBox* SteeringRangeSpin;
	UPROPERTY(meta = (BindWidgetOptional)) UCheckBox* LanCheck;
	UPROPERTY(meta = (BindWidgetOptional)) UCheckBox* MockCheck;
	UPROPERTY(meta = (BindWidgetOptional)) UButton* ApplyButton;

private:
	void BuildDefaultTree();
	void FillFromSettings();
	bool bTreeBuilt = false;
};
