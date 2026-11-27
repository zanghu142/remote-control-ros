// Copyright (c) 2026.
// 真实的 vtsrtc 传输层：把 dozer_rtc_console 使用的 vtsrtc C ABI（c_rtc.h）收敛成
// IRtcTransport 的 C++ 实现。
//
// 关键点：vtsrtc 以动态库形式在运行时加载（Windows 上是 vtsrtc.dll），本模块不静态
// 链接它。因此：
//   - 找不到库 / 缺符号时 MakeVtsRtcTransport 返回 nullptr，调用方回退到模拟端；
//   - 找到库时，Start() 调 RtcInitAgentV2 注册回调并 AddDataChannel，之后由 vtsrtc 的
//     内部线程回调 OnXxx，转发到 IRtcTransport 的 EmitXxx（子系统会再搬到游戏线程）。
//
// 库搜索顺序：FRtcConfig::LibraryPath（设置里可填）→ 环境变量 DOZER_VTSRTC_DLL →
//   vtsrtc.dll / libvtsrtc.dll → 可执行文件目录 → 工程目录 → Binaries/Win64。
#pragma once

#include "Rtc/RtcTransport.h"

#include <memory>

namespace dozer
{
namespace console
{

// 尝试加载 vtsrtc 运行库；成功返回可用传输对象，失败返回 nullptr（不抛异常）。
std::unique_ptr<IRtcTransport> MakeVtsRtcTransport(const FRtcConfig& Config);

// 探测当前环境能否加载 vtsrtc（只做加载/释放，不初始化 Agent）。
bool IsVtsRtcRuntimeAvailable();

} // namespace console
} // namespace dozer
