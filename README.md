# OnePlus Pad 3 Pro · iceland

一加平板 3 Pro（OPD2513 / SM8850P，12 GB）的 UniXNU 移植源码快照。项目仍在开发，未验证整机启动。本仓库不提供刷机镜像。

## 目录

- [UniXNU-iceland](UniXNU-iceland/) 包含板级配置、设备树、驱动、工具和 XNU 补丁，基于 [UniXNU/UniXNU-iceland 的 f77b02b](https://github.com/UniXNU/UniXNU-iceland/tree/f77b02bb8a6a51a25db03bb267cdb0e6402d2ca1) 并包含本地修改。保留[上游许可证](UniXNU-iceland/LICENSE)和各组件原有声明。
- [ag-work](ag-work/) 包含独立的实验模块、测试、脚本和补丁。部分模块尚未并入主项目。交付清单中的 WSL 用户目录已改为 `~`，对应的校验脚本会展开此路径。
- [patches](patches/) 包含两个关联仓库相对下表版本的本地修改。两份补丁分别应用到各自的仓库。

| 上游仓库 | 基准提交 | 补丁 |
| --- | --- | --- |
| [UniXNU/UniXNU](https://github.com/UniXNU/UniXNU) | `58fd80fd6f5561f0a1e7397f4828f250f798989c` | [UniXNU.patch](patches/UniXNU.patch) |
| [UniXNU/uefi-iceland](https://github.com/UniXNU/uefi-iceland) | `4972f097dbd28a88a7480f5cb3e0f20e0a7c6c4d` | [uefi-iceland.patch](patches/uefi-iceland.patch) |

在对应上游仓库的基准提交上，先用 `git apply --check <补丁路径>` 检查，再用 `git apply <补丁路径>` 应用。

## 构建注意事项

此源码快照不含设备备份、实机日志、私有固件、系统镜像、构建产物或二进制图标。如需构建依赖 `AppIcon.icns` 的工具，可从上述板级仓库的基准版本恢复对应图标。部分脚本依赖本地 SDK 和 WSL 目录，请先检查路径。板级目录中的工作流保留在子目录下，不会在本仓库自动运行。
