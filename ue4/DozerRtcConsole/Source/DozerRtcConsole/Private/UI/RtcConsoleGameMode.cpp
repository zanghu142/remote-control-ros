// Copyright (c) 2026.
#include "UI/RtcConsoleGameMode.h"

#include "UI/RtcConsolePlayerController.h"

ARtcConsoleGameMode::ARtcConsoleGameMode()
{
	PlayerControllerClass = ARtcConsolePlayerController::StaticClass();
	DefaultPawnClass = nullptr;
	HUDClass = nullptr;
}
