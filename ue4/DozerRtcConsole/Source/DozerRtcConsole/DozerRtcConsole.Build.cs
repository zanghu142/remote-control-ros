// Copyright (c) 2026. Ported from src/remote_drive/dozer_rtc_console.
using UnrealBuildTool;
using System.IO;

public class DozerRtcConsole : ModuleRules
{
	public DozerRtcConsole(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine",
			"InputCore",
			"Slate",
			"SlateCore",
			"UMG",
			"ApplicationCore",
			"RenderCore",
			"RHI"
		});

		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"Projects",
			"DeveloperSettings"
		});

		PublicIncludePaths.Add(ModuleDirectory + "/Public");

		// vtsrtc 是「运行期动态加载」（见 Private/Rtc/VtsRtcTransport.cpp -> MakeVtsRtcTransport），
		// 因此不做静态链接；这里把 vtsrtc.dll 一起拷到模块输出目录（Binaries/Win64），
		// 保证编辑器和打包产物都能在 exe 旁找到它。头文件路径保留给需要直接包含的场景。
		PublicSystemIncludePaths.AddRange(
			new string[] {
				ModuleDirectory,
				Path.Combine(ModuleDirectory, "ThirdParty/"),
				Path.Combine(ModuleDirectory, "ThirdParty/VTSRTC/include/"),
			}
		);

		if (Target.Platform == UnrealTargetPlatform.Win64)
		{
			RuntimeDependencies.Add("$(BinaryOutputDir)/vtsrtc.dll",
				Path.Combine(ModuleDirectory, "ThirdParty/VTSRTC/lib/vtsrtc.dll"));
		}
	}
}
