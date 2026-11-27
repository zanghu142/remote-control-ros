// Copyright (c) 2026. Ported from src/remote_drive/dozer_rtc_console.
using UnrealBuildTool;
using System.Collections.Generic;

public class DozerRtcConsoleEditorTarget : TargetRules
{
	public DozerRtcConsoleEditorTarget(TargetInfo Target) : base(Target)
	{
		Type = TargetType.Editor;
		DefaultBuildSettings = BuildSettingsVersion.V2;
		ExtraModuleNames.Add("DozerRtcConsole");
	}
}
