# -*- coding: utf-8 -*-
"""生成 UMG 蓝图资产（只需在编辑器里跑一次）。

用法（命令行，无需打开编辑器）：
  UE4Editor-Cmd.exe <uproject> -run=pythonscript -script="<此文件>" -unattended -nosplash

生成内容：
  /Game/UI/WBP_ConsoleRoot      -> 父类 UConsoleRootWidget   （主界面，可自由改布局/配色）
  /Game/UI/WBP_DeviceCard       -> 父类 UDeviceCardWidget    （单个设备卡片）
  /Game/UI/WBP_DetectionBox     -> 父类 UDetectionBoxWidget  （检测框）
  /Game/UI/WBP_Settings         -> 父类 UConsoleSettingsWidget
  /Game/UI/BP_ConsolePlayerController -> 父类 ARtcConsolePlayerController，默认用 WBP_ConsoleRoot
  /Game/UI/BP_ConsoleGameMode   -> 父类 ARtcConsoleGameMode，默认用上面那个 PlayerController

生成后把 Project Settings -> Maps & Modes -> Default GameMode 指到 BP_ConsoleGameMode，
界面就完全由蓝图驱动。
"""
import unreal

UI_PATH = "/Game/UI"
LOG = unreal.log


def asset_exists(package_path):
    return unreal.EditorAssetLibrary.does_asset_exist(package_path)


def generated_class_of(asset):
    """4.27 没有暴露 generated_class，直接按 "<包>.<名字>_C" 加载生成类。"""
    path = asset.get_path_name()          # /Game/UI/WBP_X.WBP_X
    package, name = path.split(".")
    return unreal.load_object(None, "{}.{}_C".format(package, name))


def apply_default(asset, property_name, value, label):
    cls = generated_class_of(asset)
    if cls is None:
        LOG("无法解析 {} 的生成类，跳过 {}".format(asset.get_name(), label))
        return
    try:
        cdo = unreal.get_default_object(cls)
        cdo.set_editor_property(property_name, value)
        asset.modify()
        unreal.EditorAssetLibrary.save_loaded_asset(asset, False)
        LOG("已设置 {} -> {}".format(label, value.get_name() if hasattr(value, "get_name") else value))
    except Exception as error:  # noqa: BLE001
        LOG("设置 {} 失败: {}".format(label, error))


def create_widget_blueprint(name, parent_class):
    full = "{}/{}".format(UI_PATH, name)
    if asset_exists(full):
        LOG("已存在，跳过: {}".format(full))
        return unreal.EditorAssetLibrary.load_asset(full)

    factory = unreal.WidgetBlueprintFactory()
    factory.set_editor_property("parent_class", parent_class)
    asset_tools = unreal.AssetToolsHelpers.get_asset_tools()
    asset = asset_tools.create_asset(name, UI_PATH, unreal.WidgetBlueprint, factory)
    if asset is None:
        LOG("创建失败: {}".format(full))
        return None
    unreal.EditorAssetLibrary.save_asset(full)
    LOG("已创建: {}".format(full))
    return asset


def create_blueprint(name, parent_class):
    full = "{}/{}".format(UI_PATH, name)
    if asset_exists(full):
        LOG("已存在，跳过: {}".format(full))
        return unreal.EditorAssetLibrary.load_asset(full)

    factory = unreal.BlueprintFactory()
    factory.set_editor_property("parent_class", parent_class)
    asset_tools = unreal.AssetToolsHelpers.get_asset_tools()
    asset = asset_tools.create_asset(name, UI_PATH, unreal.Blueprint, factory)
    if asset is None:
        LOG("创建失败: {}".format(full))
        return None
    unreal.EditorAssetLibrary.save_asset(full)
    LOG("已创建: {}".format(full))
    return asset


def main():
    root_cls = getattr(unreal, "ConsoleRootWidget", None)
    card_cls = getattr(unreal, "DeviceCardWidget", None)
    box_cls = getattr(unreal, "DetectionBoxWidget", None)
    settings_cls = getattr(unreal, "ConsoleSettingsWidget", None)
    pc_cls = getattr(unreal, "RtcConsolePlayerController", None)
    gm_cls = getattr(unreal, "RtcConsoleGameMode", None)

    missing = [n for n, c in [("ConsoleRootWidget", root_cls), ("DeviceCardWidget", card_cls),
                              ("DetectionBoxWidget", box_cls), ("ConsoleSettingsWidget", settings_cls),
                              ("RtcConsolePlayerController", pc_cls), ("RtcConsoleGameMode", gm_cls)]
               if c is None]
    if missing:
        LOG("找不到 C++ 类型，先编译模块再运行本脚本: {}".format(", ".join(missing)))
        return

    root_wbp = create_widget_blueprint("WBP_ConsoleRoot", root_cls)
    card_wbp = create_widget_blueprint("WBP_DeviceCard", card_cls)
    box_wbp = create_widget_blueprint("WBP_DetectionBox", box_cls)
    settings_wbp = create_widget_blueprint("WBP_Settings", settings_cls)

    pc_bp = create_blueprint("BP_ConsolePlayerController", pc_cls)
    gm_bp = create_blueprint("BP_ConsoleGameMode", gm_cls)

    if pc_bp and root_wbp:
        apply_default(pc_bp, "console_widget_class", generated_class_of(root_wbp), "BP_ConsolePlayerController.ConsoleWidgetClass")
    if gm_bp and pc_bp:
        apply_default(gm_bp, "player_controller_class", generated_class_of(pc_bp), "BP_ConsoleGameMode.PlayerControllerClass")
    if card_wbp and box_wbp:
        apply_default(card_wbp, "box_widget_class", generated_class_of(box_wbp), "WBP_DeviceCard.BoxWidgetClass")
    if root_wbp and card_wbp:
        apply_default(root_wbp, "card_widget_class", generated_class_of(card_wbp), "WBP_ConsoleRoot.CardWidgetClass")
    if root_wbp and settings_wbp:
        apply_default(root_wbp, "settings_widget_class", generated_class_of(settings_wbp), "WBP_ConsoleRoot.SettingsWidgetClass")

    for name in ["WBP_ConsoleRoot", "WBP_DeviceCard", "WBP_DetectionBox", "WBP_Settings",
                 "BP_ConsolePlayerController", "BP_ConsoleGameMode"]:
        full = "{}/{}".format(UI_PATH, name)
        if asset_exists(full):
            unreal.EditorAssetLibrary.save_asset(full)

    LOG("完成：蓝图在 {}/".format(UI_PATH))
    LOG("下一步：Project Settings -> Maps & Modes -> Default GameMode = BP_ConsoleGameMode")


main()
