// Copyright (c) 2026. Ported from src/remote_drive/dozer_rtc_console.
#include "DozerRtcConsole.h"

#include "Modules/ModuleManager.h"

DEFINE_LOG_CATEGORY(LogRtcConsole);

void FDozerRtcConsoleModule::StartupModule()
{
	// vtsrtc.dll 由 URtcConsoleSubsystem 的 IRtcTransport 在运行期动态加载
	// （见 Rtc/VtsRtcTransport.cpp MakeVtsRtcTransport），这里不做任何预加载。
	UE_LOG(LogRtcConsole, Log, TEXT("DozerRtcConsole module started"));
}

void FDozerRtcConsoleModule::ShutdownModule()
{
	UE_LOG(LogRtcConsole, Log, TEXT("DozerRtcConsole module stopped"));
}

IMPLEMENT_PRIMARY_GAME_MODULE(FDozerRtcConsoleModule, DozerRtcConsole, "DozerRtcConsole");
