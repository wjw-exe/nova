# NovaOS

一个从零写起的 32 位 x86 操作系统，带完整的图形桌面、网络协议栈、自研文件系统和可安装应用包格式。

```bash
git clone <your-repo-url>
cd novaos
make            # 产出 build/novaos.img
make run        # 直接启动到 QEMU
```

整个系统不依赖任何第三方 OS 代码：引导扇区、内核、文件系统、网络协议栈、窗口管理器、字库，全部是本仓库的源码。

---

## 特性一览

**图形桌面**
- 1024×768×32 VBE 帧缓冲，Breeze 风格深色主题
- 圆角窗口、多层柔和阴影、按钮/输入框/菜单的立体感
- 双缓冲合成 + 脏矩形局部重绘，拖动窗口不闪烁
- 窗口层叠、焦点、拖动、缩放、最小化
- 桌面图标、Kickoff 开始菜单、底部面板、托盘时钟、右键菜单

**输入**
- PS/2 键盘与鼠标，中断 + 轮询双路径
- 可选 TTL 光标拖尾（F4 开关）
- 诊断面板（F2）、串口诊断输出（F3）

**文件系统 NovaFS**
- 自研索引式文件系统，4 KiB 块，128 字节 inode，魔数 `NOVAFS1`
- 完整读写：创建、删除、重命名、复制、目录树
- 整盘在内存中运行，`sync` 写回磁盘
- 容量 1 MiB，单文件上限 64 KiB

**网络**
- RTL8139 驱动
- ARP / IP / ICMP / UDP / TCP
- DHCP 自动获取地址、DNS 解析、HTTP 客户端（支持 301/302 跳转、gzip）
- `ping`、`wget`、内置图形浏览器

**中文支持**
- 16×16 点阵中文字库，覆盖 GB2312 全部 6794 字符
- 中英文混排渲染，界面全中文

**可安装应用（.napp）**
- 纯文本应用包，放进 `/Applications` 即出现在菜单，无需重新编译内核
- 内建 NovaScript 脚本引擎：控件、变量、条件、跳转、文件与网络操作
- 仓库自带 7 个示例应用

**内置程序**
终端 nsh、文件管理器、NovaBrowser、文本编辑器、画图、图片查看器、计算器、系统监视器、系统设置、网络、时钟、帮助中心、关于本机、贪吃蛇、扫雷、NovaSheets 电子表格。

---

## 构建

### 依赖

| 工具 | 用途 |
|---|---|
| `gcc` 或 `i686-elf-gcc` | 编译内核（`-m32`） |
| `nasm` | 汇编引导扇区与内核入口 |
| `ld` 或 `i686-elf-ld` | 链接 ELF |
| `python3` | 文件系统打包、镜像合成 |
| `qemu-system-i386` | 运行（可选） |

Ubuntu / Debian：

```bash
sudo apt install build-essential nasm python3 qemu-system-x86
```

macOS：

```bash
brew install nasm python3 qemu
xcode-select --install      # 提供 gcc
```

### 命令

```bash
make            # 构建 build/novaos.img
make run        # 构建并在 QEMU 中启动
make clean      # 清除 build/ 与 rootfs/
```

### 运行

```bash
qemu-system-i386 -drive file=build/novaos.img,format=raw,if=ide \
    -m 256 -rtc base=localtime -nic user,model=rtl8139
```

`tools/novaos-run.bat` 是 Windows 下的双击启动脚本，会自动探测 QEMU 与固件目录。

三个参数不能省：`if=ide`（内核 ATA 驱动）、`model=rtl8139`（唯一实现的网卡）、`format=raw`（裸镜像）。

> 启动后**先点一下虚拟机窗口**，让 QEMU 捕获键鼠，否则输入会跑到宿主机。

真机启动：镜像为 MBR / Legacy BIOS 引导，**不支持 UEFI**。需在 BIOS 中关闭 UEFI、启用 CSM。

---

## 目录结构

源码平铺在仓库根目录（内核、引导、构建脚本都在同一层），生成物统一进 `build/`：

```
novaos/
├── stage1.asm      MBR，加载 stage2
├── stage2.asm      读内核、进保护模式、把 NovaFS 镜像装到 4 MiB、跳 0x100000
├── entry.asm       32 位入口（清 BSS、设栈、跳 kmain）
├── isr.asm         中断服务例程桩
├── link.ld         链接脚本（含内核栈区）
├── kernel.h        短类型别名（u8/u32/…）与 PAGE_SIZE，内部头文件
├── novaos.h        核心类型、boot_info、各子系统对外 API
├── core.c          IDT / PIC / PIT / 键盘 / 鼠标 / 堆
├── console.c       串口 + kprintf
├── fb.c            VBE 帧缓冲、图形原语、字体渲染
├── gui.c           合成器、窗口管理、脏矩形、控件
├── wm.c            面板、开始菜单、桌面图标、应用图标
├── apps.c          终端 nsh、TTL 控制台
├── apps2.c         文件管理器、编辑器、画图、计算器、设置…
├── fs.c / fs.h     NovaFS 实现与对外 API
├── ata.c           ATA PIO 磁盘
├── net.c           RTL8139 + TCP/IP 协议栈
├── script.c        NovaScript 引擎与 .napp 管理
├── browser.c / html.c   图形浏览器
├── sheets.c        NovaSheets 电子表格
├── games.c         贪吃蛇、扫雷
├── font_*_data.c   字库（由 genfont.py 生成，随仓库提供）
├── mkfs.py         生成 NovaFS 镜像
├── mkimage.py      拼装可引导磁盘镜像
├── genrootfs.py    生成 rootfs/ 树
├── genfont.py      字库生成器
├── Makefile
├── build/          make 生成的一切（不在仓库里）
└── rootfs/         生成的文件系统树（make 时重建）
```

手写 `.napp` 应用与开发文档不在本仓库中。

## 磁盘布局

```
LBA 0        stage1（MBR，含分区表）
LBA 1..63    stage2
LBA 64       内核头
LBA 65..     内核（裸二进制，加载到 0x100000）
LBA 1024..   NovaFS 镜像（1 MiB）
```

## 内存布局

| 区域 | 地址 |
|---|---|
| 内核 .text | `0x100000` |
| 堆 | 动态分配 |
| 内核栈 | 链接脚本保留 256 KiB，位于 .bss 之上 |
| 帧缓冲 | VBE 提供的线性地址 |

> 曾经内核栈硬编码在 `0x190000`，正好落在 `.bss` 范围内。BSS 增长到那里后，栈向下生长会踩坏内核全局变量 —— 表现为"代码变大就崩"。现在栈由链接脚本在 BSS 之上单独开辟，两者不可能重叠。

---

## 开发文档

**`NovaOS软件开发手册.txt`**（66 KB，14 章 + 3 附录；单独分发，不在本仓库）覆盖：

- 目录结构与构建流程
- 启动时序、内存布局、中断体系
- NovaFS 完整规范与全部文件 API
- 图形系统：绘制原语、窗口、事件、控件
- 桌面外壳、应用注册、点击派发顺序
- 网络协议栈与 HTTP / DNS / ping
- **NovaScript 完整语法、.napp 包格式、内置函数表**
- 用 C 写内置应用的完整示例
- nsh 全部命令
- 调试方法：串口日志、GDB、诊断面板、自动化测试
- **14 条真实踩过的坑**（坐标系混用、脏矩形表溢出、PIC 级联线、PS/2 符号位、printf 精度…）

## 写一个自己的应用

不需要重新编译内核。把 `myapp.napp` 放进文件系统（例如 `rootfs/apps/`）即可：

```
[NovaApp]
Name=我的应用
Exec=myapp
Comment=一句话说明
Icon=notes
Color=#3DAEE9
Desktop=1
Width=460
Height=340

[Script]
heading "标题"
field input
button "确定" -> go
print result
return

go:
let result = upper(input)
return
```

`make` 后它就会出现在开始菜单。可用图标：terminal folder home browser editor calc settings monitor game paint image clock about notes trash network disk help music。

## 调试

- **F1** 全屏命令行模式
- **F2** 屏幕诊断面板（中断计数、鼠标坐标、PIC 屏蔽字）
- **F3** 诊断信息输出到串口
- **F4** 切换光标拖尾

串口调试：

```bash
qemu-system-i386 -drive file=build/novaos.img,format=raw,if=ide -m 256 \
    -nic user,model=rtl8139 -s -S
gdb build/kernel.elf -ex "target remote :1234" -ex "b kmain" -ex c
```

TTL 串口控制台（无显示器也能用）：

```
mouse <x> <y>      移动指针
press <btn> <x> <y>    按下
release <btn> <x> <y>  抬起
click <btn> <x> <y>    单击
type <文本>        注入按键
icons <名称> [尺寸]    把图标渲染成 ASCII 输出
blitstats          查看合成写入像素数
```

---

## 已知限制

- 单文件上限 64 KiB，文件系统总量 1 MiB
- 无分页、无用户态，所有代码运行在 ring 0
- 只支持 RTL8139 网卡
- 仅 Legacy BIOS，不支持 UEFI
- 修改文件后需执行 `sync` 才会写入磁盘
- NovaScript 无字符串索引与数组，复杂逻辑需用 C 写内置应用

---

## 许可证

MIT，见 [LICENSE](LICENSE)。若要改用其他许可证，替换该文件并更新本段说明即可。
