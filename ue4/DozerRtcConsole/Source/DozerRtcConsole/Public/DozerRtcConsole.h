// Copyright (c) 2026. Ported from src/remote_drive/dozer_rtc_console.
#pragma once

#include "CoreMinimal.h"
#include "Modules/ModuleManager.h"

DECLARE_LOG_CATEGORY_EXTERN(LogRtcConsole, Log, All);

class FDozerRtcConsoleModule : public FDefaultGameModuleImpl
{
public:
	virtual void StartupModule() override;
	virtual void ShutdownModule() override;
};
