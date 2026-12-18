# 音频设备模块

`rtc_audio` 使用 SDL3 统一封装 Windows、Linux 和 Jetson 上的音频设备枚举、PCM 采集和播放。

- 输入和输出均使用 8000、16000、32000 或 48000 Hz 的单声道或双声道有符号 16-bit 交错 PCM，每帧 10 ms。
- 输出按远端 PCM 帧格式创建 SDL 音频流，由 SDL 完成到实际播放设备格式的转换。
- 播放队列默认限制为 60 ms，溢出时逐个丢弃最旧的完整音频帧；超过 300 ms 硬上限才清空队列。统计项可用于观察丢帧、硬清空和写入失败。
- 设备 ID 仅用于一次枚举结果；持久化和重新打开设备时使用设备名称，`default` 表示系统默认设备。

音频采集和播放由 `rtc_edge` 与 `rtc_console` 复用。模块不修改 `vtsrtc` 的导出 C ABI。

## RTC 对讲

两端保持全双工。远端播放期间，本端麦克风继续采集并发送，播放参考用于回声消除。AEC3 使用 32 个 10 ms block 的自适应滤波器尾部，覆盖约 320 ms 的多径声学路径，代价是更多处理器负载和收敛时间。近端活动平均窗口缩为两个 block，减少双讲时对近端讲话的抑制。车辆速度和摆位会改变回声路径，真实硬件仍须压测处理器余量、回声残留和双讲清晰度。

现场验收时让客户端持续说话，车端间隔插话两次，检查双方能否听清对方，尤其留意插话开头是否被截断、车端停止说话后客户端是否又听到自己。

采集线程有数据就读取。积压上限按一个 SDL 设备周期向上取整到 10 ms，再留一帧余量，最多 100 ms。无法查询周期时使用 60 ms。ROS 发布和订阅均保留最近 10 帧，允许设备一次交付多个音频帧。

控制台加入房间时默认采集系统麦克风。静音保留采集、暂停发送，选择“已禁用”会停止采集。媒体统计的播放成功按 SDL 接收入队计数，无法证明设备实际发声。连续三次入队失败或设备打开失败后，控制台每秒最多尝试重开一次。

播放延迟估算扣除刚入队的 10 ms，包含设备缓冲，不含系统和驱动的未知延迟。已交给 APM 的参考帧无法撤回，发生丢旧时参考仍可能与实际播放短暂不一致。回声消除状态要求近一秒采集和参考均处理成功，不衡量消除效果。

### 客户端延迟听到自己的声音

保留客户端麦克风，车端人员安静，让客户端连续说话。先让 Jetson 使用耳机或关闭外接音箱的物理音量，保持软件播放和采集运行。如果重复声消失，优先检查扬声器到麦克风的声学耦合和车端 AEC。如果仍能听见，检查实际采集源是否为输出监听（monitor），再单独静音车端采集源，确认回声是否经车端麦克风链路返回。

```bash
ros2 topic hz /audio/capture
pactl list short sources
pactl list short source-outputs
grep -E 'External APM|AudioProcessing|APM .*failed' "${ROS_LOG_DIR:-${ROS_HOME:-$HOME/.ros}/log}/rtc_agent.log" | tail -20
```

双向音频连续时，每 1000 ms 的 `capture_frames` 和 `render_frames` 应各约 100，实际窗口见 `window_ms`。只让客户端说话时，对比车端参考 `render_dbfs`、原始麦克风 `mic_dbfs` 和处理后 `processed_dbfs`。数值越负越安静，-100 表示无采样或静音。近端说话、环境噪声及自动增益都会影响电平差。日志只统计能量，不保存录音。

两端 rtc.cfg 的 audio.processing.stream_delay_base_ms 接受 0 到 300 的整数，默认 60。可按实测回环延迟减去播放队列估算值调节。可选网络配置如下，省略或保留空对象沿用 WebRTC 默认值。

| 字段 | 类型和范围 | 建议起点 |
| --- | --- | --- |
| audio.codec.audio_network_adaptor | 布尔值，效果取决于 WebRTC 内置策略 | false |
| audio.codec.max_bitrate_bps | 整数 6000–510000，RTP sender 上限 | 32000 |
| audio.jitter_buffer.audio_jitter_buffer_min_delay_ms | 整数 0–10000 | 20 |
| audio.jitter_buffer.audio_jitter_buffer_max_packets | 整数 20–2000 | 100 |

当前 WebRTC 的 min_bitrate_bps 仅针对视频，AudioOptions 不提供 Opus 带内 FEC 开关。未改写 SDP。AudioRTP 日志按实际间隔计算码率，首个样本为零。缓冲延迟为累计平均，ratio 为累计隐藏采样占比，此版没有直接导出 NetEq expand_rate。RTT 优先使用 RTP 报告，缺失时使用 ICE 候选对，缺失的时延显示为 -1。
