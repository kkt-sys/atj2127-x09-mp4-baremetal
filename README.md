# ATJ2127 / X09 MP4 Bare-Metal Reverse Engineering & Game Suite

把一台几十块钱的国产 **X09 / XLX-27530 MP4 播放器（主控 Actions ATJ2127, MIPS32 M4K）** 从零逆向，在 **仅 ~127 KB 片内 SRAM** 中打造的全套裸机 3D 引擎、游戏与暗黑黑客掌机系统。

> **100% 安全运行模式**：本项目所有自研程序均通过 USB ADFU 模式加载到片内 SRAM 执行，**不改写片内 NAND 闪存**。拔掉 USB 线并拨动底部 `ON/OFF` 开关彻底断电重启，即可随时恢复原厂系统。

---

## 硬件逆向规格（实机验证）

| 模块 | 逆向确认规格 | 关键寄存器 / 引脚 |
| :--- | :--- | :--- |
| **主控 SoC** | Actions `ATJ2127`（LQFP-64，MIPS32r2 M4K，`CP0_PRId=0x00018769`） | 可用安全裸机 SRAM：`0xbfc20000` ~ `0xbfc3fe00`（~127 KB） |
| **屏幕 LCD** | `240×320` RGB565 竖屏（GalaxyCore 8080 并口） | 控制器 `0xc00d0000`，RST=`GPIOA0`，CS=`GPIOA15` |
| **背光 PWM** | 硬件 16 级可调亮度（`0..15`，支持毫秒级频闪特效） | `GPIOA16`，亮度位 `0xc0090028[3:0]` |
| **电容触屏** | Hynitron `CST816` 软件 I2C（支持禁用自动休眠 `0xFE=0xFF`） | `GPIOA31` (`0x80000000`) + `GPIOB11` (`0x00000800`)，RST=`GPIOA22` |
| **实体按键** | 右侧 3 键（`+` / 中键 / `-`） | LRADC `0xc002003c[5:0]`；中键 `0xc0020054[31]` |
| **音频输出** | 片内 48 kHz 立体声 DAC + 外放喇叭功放（零阻塞交错混音） | DAC `0xc0050000..18`，外放使能 `GPIOA1` + `GPIOB1` |
| **闪存 / 蓝牙** | SK hynix `H27UBG8T2CTR`（4 GB NAND）/ Realtek `RTL8761AT` | 40 MHz 晶振，看门狗喂狗 `0xc012001c \|= 1` |

---

## 项目包含的自研裸机程序

1. **`darkos.c` — 《CYBER-X09 DARK OS》四合一暗黑黑客掌机系统（王炸推荐）**
   - **伪装原厂 MP4 陷阱（Decoy Trap）**：伪装土味原厂桌面，触碰即触发 VHS 撕裂花屏、硬件 PWM 背光 0↔15 爆闪、真实芯片 RAM Hex 泄漏警报。
   - **活体 3D 血红巨眼（The Eye）**：全屏充血巨眼实时平滑追踪手指，戳中瞳孔触发怒吼与背光爆闪。
   - **后室 3D 恐怖逃生（Backrooms 3D）**：第一人称手电筒聚光照明、心跳+恐怖弦乐、VHS 噪点撕裂、微笑黑影实体追杀与全屏 Jump Scare。
   - **真 3D 多边形实时光照引擎（3D Engine）**：纯整数 3D 矩阵旋转、实心面着色、线框切换、3D 霓虹虫洞隧道，支持触屏 360° 惯性拨转。
   - **黑客帝国代码雨主控台**：按机身侧面中间键或右上角 `[OS]` 随时呼出切换。
2. **`doom.c` — 《DOOM X09》全纹理 3D 毁灭战士**
   - 120×160（横 2× 推屏 240×160）全纹理 DDA 光线投射、距离光影、Z-Buffer 遮挡、3 种恶魔（IMP / Pinky / Cacodemon）、3 把居中第一人称武器（手枪 / 双管霰弹枪 / 加特林）、动态 Doomguy 头像状态栏、3 关迷宫与重金属 BGM。
3. **`racer3d.c` — 《OUTRUN 3D X09》第三人称伪 3D 追尾赛车**
   - 日落渐变天空与视差远山、带离心力的弯道与上下坡起伏公路、近大远小 3D 车辆与棕榈树、触屏左右键+滑屏双控、氮气护盾与实时引擎声浪。
4. **`racer.c` — 《TURBO X09》俯视街机赛车**
   - 4 车道条带零闪烁渲染、随指拖动操控与实时 48 kHz 音频引擎。
5. **`tetris.c` — 彩色 8-bit 音效俄罗斯方块**
   - 3D 倒角方块、阴影落点预览、触控按钮与侧键双控。
6. **`lcd_demo.c` / `my_hello.c`** — 屏幕点亮验证程序与 MIPS32 最小裸机验证程序。

---

## 目录说明

- `darkos.c` / `doom.c` / `racer3d.c` / `racer.c` / `tetris.c` / `lcd_demo.c` / `my_hello.c`：裸机 C 源码（零浮点、零标准库依赖）
- `start_local.s` / `adfus_asm_local.s`：MIPS32 启动汇编入口
- `payload_*.ld`：SRAM 链接脚本（基址 `0xbfc20000` / `0xbfc18000`）
- `adfu_tool.py`：Windows 原生 SCSI 直通软切 ADFU 模式工具（`0xCC` / `0xCB 0x21`）
- `adfu_client.py`：基于 `pyusb` + `libusb-package` 的 ADFU 内存读写与执行客户端
- `dump_firmware.py`：只读 NAND 固件备份脚本
- `mips16_disasm.py`：自研轻量 MIPS16e 反汇编脚本（用于分析原厂驱动）
- `build_and_run.ps1`：Windows PowerShell 一键编译与载入脚本

---

## Windows 环境依赖与一键运行

### 1. 依赖安装
```powershell
pip install pyusb libusb-package ziglang capstone
```
首次进入 ADFU 模式（`USB\VID_10D6&PID_10D6`）时，需使用 **Zadig** 为该设备安装微软 `WinUSB` 驱动。

### 2. 编译 `adfus.bin`（依赖参考项目 `actions_flash`）
本项目 ADFU 阶段引导器参考了开源项目 [ilyakurdyukov/actions_flash](https://github.com/ilyakurdyukov/actions_flash)：
```powershell
git clone https://github.com/ilyakurdyukov/actions_flash.git
python -m ziglang cc -target mipsel-freestanding-eabi -mcpu=mips32r2 -Os -fno-PIC -fno-PIE -mno-abicalls -fno-builtin -nostdlib "-Wl,-e,_start" -T payload_adfus.ld adfus_asm_local.s actions_flash/payload/adfus.c -o adfus.elf
python -m ziglang objcopy -O binary adfus.elf adfus.bin
```

### 3. 一键编译并刷入 MP4 片内 SRAM 运行
```powershell
# 可选目标: darkos | doom | racer3d | racer | tetris | lcd_demo
.\build_and_run.ps1 darkos
```

### 4. 如何退出并返回原厂系统？
1. **先拔掉 USB 线**（避免 USB 5V 反向给主板供电导致未真正断电）；
2. 将底部 `ON/OFF` 开关拨到 `OFF` 等待屏幕彻底熄灭；
3. 拨回 `ON` 即可恢复 100% 原厂系统。

---

## 免责与安全提示
- 本仓库**不包含任何原厂闭源固件文件**，仅包含纯原创学习代码与工具脚本。
- 所有操作仅供嵌入式学习与硬件逆向研究使用，风险自负；老旧电子设备请注意检查锂电池是否鼓包，切勿长时间无人看管充电。

## 致谢
- 感谢 [ilyakurdyukov/actions_flash](https://github.com/ilyakurdyukov/actions_flash) 提供的 Actions ATJ2127 ADFU 协议与 `adfus` 思路参考。
