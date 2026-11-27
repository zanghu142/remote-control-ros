// Copyright (c) 2026. Ported from src/remote_drive/dozer_rtc_console.
using UnrealBuildTool;
using System.Collections.Generic;

public class DozerRtcConsoleTarget : TargetRules
{
	public DozerRtcConsoleTarget(TargetInfo Target) : base(Target)
	{
		Type = TargetType.Game;
		DefaultBuildSettings = BuildSettingsVersion.V2;
		ExtraModuleNames.Add("DozerRtcConsole");
	}
}
