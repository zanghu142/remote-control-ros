// Copyright (c) 2026.
// 不依赖关卡资源：GameMode 只需要一个本地 PlayerController 把界面挂上去。
#pragma once

#include "CoreMinimal.h"
#include "GameFramework/GameModeBase.h"
#include "RtcConsoleGameMode.generated.h"

UCLASS()
class DOZERRTCCONSOLE_API ARtcConsoleGameMode : public AGameModeBase
{
	GENERATED_BODY()

public:
	ARtcConsoleGameMode();
};
