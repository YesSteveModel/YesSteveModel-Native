# 构建指南

以下是面向贡献者的通用构建流程，主要用于本地开发、测试和日常贡献，可能与维护者所使用的发布环境不完全一致。

本项目的依赖比较杂，且需要适配多种目标平台。维护者会尽力保证这套构建流程可用，但无法确保在每台机器、每种构建环境的组合下都能成功构建。

如果在构建过程中遇到问题、需要协助对齐预期的构建环境，或想排查发布版与本地构建的差异，请在贡献者交流群中寻求帮助。

## 0. 前置要求

- Git >= 2.49（很重要）
- 良好的网络环境（能流畅访问 GitHub)
- 仅 Windows：Visual Studio 2022+ (启用 C++ 负载和 CMake 组件)
- 仅 GNU/Linux：build-essential（支持 C++23）
- 仅 Android：Android NDK（支持 C++23）
- 仅 macOS：XCode（支持 C++23）
- CMake >= 3.29 + Ninja （VS 和 NDK 已集成）
- NASM
- Conan >= 2.28
- 确保 `PATH` 环境变量里没有 Yasm

如果要复现官方构建，见[官方构建环境](official-build-environment.md)。

## 1. 构建项目

Windows 如果使用 Visual Studio MSVC 进行构建，先通过 vcvars 配置命令行环境。

```powershell
.\bootstrap.cmd build native
```

Linux 和 macOS

```bash
./bootstrap.sh build native
```

完成后可使用支持 CMake 的 IDE 打开并索引此项目。

## 2. 运行单元测试

Windows：

```powershell
.\bootstrap.cmd test native
```

Linux 和 macOS：

```bash
./bootstrap.sh test native
```
