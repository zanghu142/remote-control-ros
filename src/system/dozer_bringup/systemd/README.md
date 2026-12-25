# systemd 服务

车端开机自启的 service 文件放在这里，统一以 `dozer-` 开头，例如 `dozer-bringup.service`。
`dozer-bringup.service.in` 是 `jetson_autostart/install.sh` 使用的用户级服务模板，
安装到 `~/.config/systemd/user/`；修改前先在 README 的变更记录中说明。
