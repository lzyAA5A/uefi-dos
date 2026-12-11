# UEFI-DOS

[English](README.md) | **简体中文**

**用 UEFI 重写的 DOS。** 一个可在 x86_64 与 IA32 固件上以 UEFI 应用形态启动的小型
DOS 兼容运行环境：自己挂载 FAT32、自带类 `COMMAND.COM` 的命令解释器，并通过内置
8086 解释器运行 16 位实模式 DOS 程序 —— 一套"类似 V86"的软件兼容层，**不依赖 BIOS，
也不依赖硬件虚拟化**。

它就是一个 `.EFI` 文件，而 DOS 程序看到的是 **MS-DOS 4.0**
（`INT 21h AH=30h` 返回 `AX=0x0004`）；在此基础上补上 DOS 从未有过的东西：
FAT32、64 位 UEFI 启动、FAT16 大容量卷、原生 32/64 位 DOS API，以及 386 保护模式
与 DPMI 0.9 宿主。

当前版本 **1.11.7**。本机验证过：8086 + 186/286 + **8087** 指令测试集 96/96、宿主测试器的 shell / FAT16-32 / 双卷检查、1.9 GB FAT16 卷上 1.5 GB 单文件的写入与读回、切割文件拼接、
**8 GB 扩展内存池**（认领 8 GB、写入并校验 64 MB、连 4 GB 之后最末尾的 64 KB 也校验、两个 4 GB-64 KB 的块）、`XMSTEST.COM` 在**被模拟的 CPU 里**走完八步 XMS 调用、
QEMU + OVMF 的 x86_64 与 IA32 启动测试、发行镜像能起动到可交互的 `C:\>`、Windows 1.01 与 1.04 都能跑到桌面且指针可用，
以及 **Windows 1.01 从 U 盘启动**（见 [`docs/windows1x.md`](docs/windows1x.md) 第 49 轮与 [`docs/hugemem.md`](docs/hugemem.md)）。
另有 2 项只有在提供真实 MS-DOS 2.11 / MS-DOS 5 软盘镜像时才运行（`UEFIDOS_DOS211`、`UEFIDOS_DOS5`），默认跳过。

1.11.7 是诊断轮：解释 Windows 2.03 的装载器为什么拒绝装载自己的内核。Windows 的堆分配器沿空闲链 `9FA1+6 -> 0E1A -> 0E1C -> 9FBE -> FFFF` 走，唯一真实空洞只有 **27 段**，而模块要 **63 段**；于是 `mov es,ax` 拿到 AX=0，64 字节的 NE 头被拷到中断向量表上。单次运行把那个空洞大小强改成 0x5A46 后，装载器返回真段（AX=0E1D），头落到 `0E1D:0`，段陷阱消失——2.03 随后在新装载的段里跑了几千万步。同时修掉：`UEFIDOS_WATCH_WRITE` 只挂在 `emu_wb`，32 位写路径 `emu_wb32` 完全看不见，之前所有“这里没人写过”的结论都是错的；现在两条路径都监视，模块数据段只有一个写入者（`0E68:983F`，Windows 自己的 BSS 清零）。

1.11.6 修掉了上一轮排查绊住自己的两件事，并把结论钉死。之前所有关于 Windows 2.03 的静态
阅读都用错了模块基址（差了 0x6E0）：`cs:0x5CAF` 其实在文件偏移 `0x638F`；按正确基址，活内存与
`WIN200.BIN` 只有 133 / 224288 字节不同 —— 模块是完好装载的，模拟器没有弄坏它。死结因此也完整
解释清楚了：装载器向 `5CAF` 要目标段，它返回 0（「还没有模块」那条路读 `cs:[0x20]`，而文件里这个
字段本来就是 0），于是 `mov es,ax` 之后 64 字节 NE 头盖掉了中断向量表；MCB 内存链是无辜的
（那一刻转储出来是 WIN.COM 自己的块 + 583 KB 空闲）。新增 `tools/arena.asm` → **ARENA.COM**：
像那个年代的工具一样用 `INT 21h AH=52h` 自己走内存链，一写就暴露我们从不填 MCB 的程序名字段
（工具只会打印 `name='........'`），`arena_setup()` 现在会填、`arena_free()` 会清。另外发现
**`build.ps1` 根本解析不了**（一个多余的引号让字符串没有结束符），README 里的构建路径直接报六个
解析错误，现已修好。

1.11.5 是 Windows 2.03 排查用的**诊断版本**。新增两个宿主开关：
`UEFIDOS_WATCH_WRITE=<线性地址>[:长度]` 打印落进某个窗口的每一次写及其来源指令，
`UEFIDOS_FORCE=<线性地址>:<字值>` 持续把某一个字钉成指定值 ——「这个单元会不会改变结果」
现在一次运行就能回答。`docs/windows1x.md` 的 Round 55 把 2.03 的模块装载器摸清了：
它只有一个调用者（`0E68:810D`），从一个栈上描述块里读出一份完整的 NE 头（版本 5.1），
算出头部大小 `0x3D3`，然后向段申请例程 `0E68:5CAF` 要目标段 —— 拿回来的是 0，
于是装载器把整张段表重建到了 `0000` 段里。另外 `WIN200.BIN` 的 MZ 重定位项数是 **0**
（`crlc = 0`）而且它不是 NE 文件，所以重定位和头部损坏都可以排除。

1.11.4 修掉 Windows 2.03 目录树里一个**只有 1 字节的程序**，并把三条解释关掉。
2.03 媒体的扁平化转储里带着名为 `WINDOWS_<NAME>` 的占位桩，其中
`WINDOWS_MSDOS.EXE` 只有 **1 字节**；安装脚本去掉前缀后按目录顺序拷贝，
这个桩就盖在真正的 46224 字节 MS-DOS Executive 上，而 `SYSTEM.INI` 里写着
`shell=msdos.exe`。现在先拷真名文件，`WINDOWS_` 文件只用来补空缺。
引导本身：新的宿主开关 `UEFIDOS_WATCH_WRITE=<线性地址>[:长度]` 会把落进某个窗口的每一次写
连同「是哪条指令写的」一起打印出来；对准加载器读的模块状态 `cs:[0x0020]` / `cs:[0x0022]` 之后，
它证明**没有任何代码写过这两个字**；把程序装载段从 `1000h` 换到 `2000h`、`3000h`、`4000h`，
崩溃位置正好跟着平移，性质一点不变；固定与不固定时钟周期的五次运行都停在同一条指令上。

1.11.3 把**DOS 数据结构整体搬进低内存**，Windows 2.03 不再报 `Incorrect DOS version`。原来列表指针（list of lists）、DPB 链、SFT 和可换页数据区都在 `F000`（线性 960KB），现在搬到 `0100h` 段（线性 `1000h`）——因为 Windows 2.x 是靠**扫描前 512KB 内存**来找 DOS 内部结构的：`0E68:A3A1` 那段代码在找**三个等间距的 `CON `**，把间距当作 SFT 表项长度，所以 SFT 必须在低内存、而且表项里要有设备名（句柄 0-4 是 `CON CON CON AUX PRN`，空格补齐，和真 DOS 一样）。两处都到位后，2.03 能设图形模式、装中断向量、开关文件、跑几千步；现在卡在**下一个**问题——它自己的加载器在第 3058 步把 64 字节 NE 头盖到 0 段，因为一个辅助例程要从 `线性 40F4h` 的表项读段指针，而我们那儿是 0。[`docs/windows1x.md`](docs/windows1x.md) 第 52 轮有完整反汇编和下一个要查的问题。

1.11.2 在低内存里建起了 DOS 的**设备驱动链**（`0050h`：CON、AUX、PRN、CLOCK$、NUL，真实 DOS 的 0x12 字节头长，带 next 链，入口指向一个 RETF）——真 DOS 本来就有这条链，而我们把设备全在核心里拦截，所以低内存一个设备头都没有；很多程序正是靠找到它来定位 DOS 的内部结构。Windows 2.03 就是这样：它的失败路径会在 512KB 以下扫描字符串 `"CON "`、开/关 5 次 CON，然后打印那句通用的 `Incorrect DOS version`。现在扫描能找到了（指令级 trace 验证过），Windows 1.01/1.04 不受影响，`--itest` 仍是 96/0——但 **2.03 依然进不去桌面**：追下去发现那段扫描其实是**失败后的清理/报错路径**，真正的失败在它上游。2.03 还需要的是一整套 DOS 内部结构（SFT/CDS/DPB 放进低内存）、PSP 里的程序名字段、以及 XMS——那是另一个规模的项目；[`docs/windows1x.md`](docs/windows1x.md) 第 51 轮记录了这次测到的全部细节，同时留下四个运行期工具（`UEFIDOS_TRACE_WINDOW`、`UEFIDOS_DUMP_AT`、`UEFIDOS_DUMP_MEM`、`UEFIDOS_HALT_BYTES`）。

1.11.1 修掉"打开时钟就卡死"——顺带修好了 Windows 的**所有定时器**。根因是 `0040:006C` 这个 BIOS tick 计数器有**三个主人**：我们的 `INT 8` 桩每次中断都给它加一；Windows 1.x 把同一个双字当成自己的时间基准（一次运行里内核写了 **12,882 次**，探针 `UEFIDOS_TRACE_TICKW=1` 数出来的）；而模拟器还每 4096 步用自己的计数把它整个覆盖。于是 Windows 设好基准几千条指令后读回来，发现数字变小了，判定时间倒退、把"一秒窗口"重置——`WM_TIMER` 因此永远不会到期，而时钟只在自己定时器触发时才重绘，就一直停在启动时画的那一帧。现在这个地址归客户机所有：模拟器不再周期改写，`INT 1Ah AH=00` 只读不写（真 BIOS 就是这样）。模拟器里钟面一次运行变化 **13 次**（之前是 0 次、画面完全静止），之前那 5-6 根叠在一起的残影秒针也没了。另外留下两个诊断开关：`UEFIDOS_TRACE_TICKW=1`（谁在写 `0040:006C`）、`UEFIDOS_HALT_BYTES=n`（步数用尽时把 `CS:IP` 附近的字节倒出来）。

1.11.0 讲的是三件事：时间、显示模式、内存。**时间**：客户机原本能读到两个时钟——`0040:006C` 的 BIOS tick 和 `INT 1Ah AH=00`——而它们是两个不同的来源算出来的，真机上因此差了几百倍（跑分自诊断打印的 `units=2 maxgap=4773 el=7159` 就是证据：没有回绕，是 PIT 压根没走）。现在客户机能看到的每一个时钟都来自模拟器每 18.2 Hz 加一的那个计数器；平台时钟也不会再因为"启动服务还没就绪时被问过时间"就把自己永久锁在固件 RTC 回退上（那只有整秒精度），并且加了单调钳制。新命令 `CLOCK` 用固件自己的 `Stall()` 去量这个平台时钟——模拟器时钟出问题时，它会直接把错的那个数字打出来。**显示模式**：关掉 Windows 之后画面不再缩成一小块——离开图形模式时固件还停在 4 倍放大的 GOP 模式上，80x25 的文字就被画进 2560x1440 的帧缓冲里；`plat_video_text()` 现在先把 80x25 控制台模式切回去。**内存**：16 位机器永远不会真的"寻址 8 GB"，但它可以通过 XMS 和窗口**够到** 8 GB，所以现在有了稀疏内存池（8 GB 地址空间，写哪一页才提交那一页 64 KB）、完整的 XMS 驱动（`INT 2Fh AX=4310h`，版本 3.00，alloc/free/move/lock/HMA/A20）、原生窗口 API（`INT E0h AH=FDh` `AL=10h..14h`），以及真正可用的高位内存区（XMS 交出 HMA 后 `FFFF:0010`..`10FFEF` 可读写）。`MEM8` 在 shell 里走一遍池子（认领 8 GB、47 ms 内写入并校验 64 MB、连 4 GB 之后的最后 64 KB 也校验），`XMSTEST.COM` 则在 DOS 里用标准 ABI 做同样的事。Windows 2.03 又往前走了一步（内核载入、图形模式设好、交换文件已创建）才在自己的初始化里放弃；细节见 [`docs/windows1x.md`](docs/windows1x.md) 第 49 轮和 [`docs/hugemem.md`](docs/hugemem.md)。

1.10.4 带来第一批**真机**跑分，同时修掉"没有数字"的那几行。在 ASUS TUF Gaming F16（i9-14900HX）上，16 位套件报出 17,664,000 ALU 次/秒、126 MB/s 的 `rep movsw`、每秒 261 万次 `INT 21h`、从 U 盘读盘 14.7 MB/s；原生 64 位探针测到 2.41 GHz 的 TSC 和 67 亿 ALU 次/秒——**EFI 版本解释客户机的速度是宿主测试器的 2.6 倍**，因为测试器每一步都带了 EFI 版本没有的宿主开销。有四行（x87 链、FSQRT、CGA 文本填充、筛法）报的是 `<no usable PIT clock>`，而同一个二进制在测试器里 16 项全有数字。超时分支只有在循环跑过之后才可能到达，所以这四项不是死循环——是**计时累加器**在 200 tick 的看门狗内没攒够一秒。能做到这件事的机制只有两种：两次轮询之间隔得比 16 位 PIT 计数器一次回绕能表达的 54.9 ms 还远，或者 BIOS tick 计数在某类指令流下突发跳动、把看门狗提前触发。现在超时行会打印 `units=`、`maxgap=`、`el=`，一次运行就能分清是哪一种。

1.10.3 是同一只“点击”，只是故障在更外面一层：宿主测试器里双击 `CALC.EXE` 已经能打开计算器，可真机上无论有线鼠标还是触摸板都点不动，而指针走得完全正常。指针能走、按键全无，从外面看就是“只有按键这一路坏了”，而客户机那一半已经被测试器证明是对的，所以丢的地方在固件边界。按键以前是把固件公布的**每一个**指针句柄做按位或，而笔记本会同时公布好几个——USB 鼠标、I2C 触摸板，还常常有一个永远用同样内容应答的桩句柄。只要其中任何一个报“左键按住”，这个或值就冻结成常量，客户机从此再也看不到任何设备发来的按键**变化**，而移动照旧（移动走的是“每次只认一个赢家”的通路，根本不看 `btns`）。现在一个设备必须先证明自己是真输入——它动过，或者它自己的按键相对自己上一次采样变过——才允许谈按键；`MOUSE` 末尾还会在屏幕上给一句结论：`mouse: buttons seen during the probe: N change(s)`。这里是 0，就说明固件根本没把按键交给任何应用，客户机再怎么改也点不动。

1.10.2 是“点击”。上一轮把移动修好了，指针能走了，但按键毫无反应：选不中文件、打不开菜单、双击也无效。
原因是模拟的总线鼠标卡把按键放在数据包的按键位上，而 Windows 自己的驱动会从每个数据包拼一个字——bit 0 是“动过”，
bit 1-4 是左/右键的按下与抬起——但它**只有在“动过”位置位时才把这个包交给 Windows**，Windows 那半边也只认这几个位。
单独一次按键没有位移，包就被丢掉了；指针之所以一直正常，是因为移动包本来就带着那一位。
现在卡在按键包里附带一个计数，符号跟着按键方向（按下 +1、抬起 -1），一次点击的两个包正好抵消，指针不会漂移，
而 Windows 终于能看见按键。宿主测试器里实测：双击 `CALC.EXE` 启动了计算器，`File` 按住拖到菜单项再松开会弹出 Run 对话框，
Windows 1.04 同样能双击启动 Calendar。另外两个宿主侧的新工具：`UEFIDOS_NO_PTR_OVERLAY=1` 让截帧只显示客户机自己画的东西
（它证明了屏幕上那个箭头是 Windows 自己的光标，不是我们叠的），`UEFIDOS_TRACE_MOUSE` 的汇总会计下每一个卡端口访问和每一次 IRQ5 投递。
1.10.1 是一个结构体定义里的一个类型宽度错误，它一次性解释了连续三次的真机报告。上一轮指针不再满屏
乱飞，但**只能在同一行左右移动**，而且**点击完全无效**：`EFI_SIMPLE_POINTER_STATE` 被声明成 `INT64`
字段，而所有固件填的都是 EDK2 的 32 位版本，于是我们的 `X` 读到的是 `X | Y<<32`（就是最初那次满屏
乱飞的来源），我们的 `Y` 落到了 EDK2 的 Z 字段上——它永远是 0，所以指针只能沿一条线走——而两个按键位
落在固件真正写过的 14 字节之外（读到的是栈上的残留，通常为 0），所以点击永远到不了。现在字段改回
`INT32` + 两个标志，并且加了两条编译期断言：一旦布局偏离 16/32 字节，构建直接失败。1.10.0 的
"只让一个设备动指针"现在按**轴**生效：只会报 X 的设备再也冻不住 Y。`MOUSE` 也补上了本该一次就查出
这个问题的诊断：`raw=` 一列（固件自己报的原始计数，未经我们折半和夹取）、探测 10 秒前后各打一次设备表、
一行 `ps/2 aux:` 状态，以及一句明说的结论"counts arrive on one axis only"。

1.10.0 是跑分的一轮，而它从指针说起。真机上鼠标能被识别，但一动指针就**满屏乱飞**：1.9.3 把固件
发布的每个指针 handle 的运动量**相加**，而固件经常把同一个物理鼠标（或一个反复上报同一个计数的
触控板 handle）当作两三个 handle 发布，于是 guest 收到的是手实际运动量的两三倍。现在的规则是
**只让一个设备动指针**（winner-take-one）：每个设备照样问，只有本轮移动最多的那个能移动指针，
按键仍然按位或；连续 128 次上报完全相同的计数视为"卡住的设备"并忽略；单次异常值被夹到 96 个
计数；绝对坐标设备的 `Mode` 范围为空或荒谬时不再采信。`MOUSE` 命令现在还会打印每个设备的
表格（`moves=`、`last=`），指针出问题时第一个要知道的就是"到底是哪个 handle 在动"。
另外指针改成按墙钟轮询（每 2 ms 一次）而不是每 1024 条指令——在快机器上那等于每秒四万次固件
调用，吃掉了三分之一的整机性能。

跑分就是 `BENCH`。**AUTOBANCH 2.0**（`tools/autobanch.asm`，16 位、只用 8086 指令）跑 16 个
1 秒窗口——原来的 ALU/MUL/DIV/内存/INT 21h/磁盘，加上 **x87 运算链、FSQRT、手写一整帧
640x200x256（INT 10h mode 13h，直接写 A000）、CGA 文本显存填充、埃拉托斯特尼筛、插入排序、
CRC16、8x8 整数矩阵乘**——并且**自己写成绩单**：`B<年月日>.TXT`（2026 年 11 月 28 日是
`B261128.TXT`），用 DOS 日期（`INT 21h AH=2Ah`）生成文件名，以追加方式打开，所以 32/64 位
原生跑分也会写进同一个文件。`TOOLS\BENCH64.EXE`（`sdk/examples/bench.c`，用 `RUN64` 启动）
在 64 位原生下做同样的事，用 RDTSC 计时：ALU、MUL、DIV、拷贝、填充、double 浮点链、牛顿开方、
到 65536 的筛法、1024 元素插入排序、CRC32、32x32 矩阵乘。`TOOLS\BENCH32.EXE` 是它的 32 位
双胞胎——64 位内核只跑 64 位镜像，所以它要用 `BOOTIA32.EFI` 启动。`TYPE B*.TXT` 就能看成绩
（TYPE 现在支持通配符，因为批处理文件没法知道今天的日期）。

1.9.3 让真机**自己说清楚指针为什么不走**。第一个跑起这套 U 盘的笔记本（关掉安全启动、
Windows 1.01 已经进桌面）无论是自带的触控板还是另插的有线 USB 鼠标都不动指针，而从应用里
看这两种情况一模一样：没有任何指针协议。于是固件层现在：(a) 枚举结果为空时，对每个 handle
跑一次 `ConnectController(..., TRUE)` 驱动绑定（就是 UEFI Shell 的 `connect -r`）——
在 Fast Boot 固件上，开机后才插上的鼠标正是靠它才会出现；(b) **同时轮询固件发布的每一个**
指针 handle，而不是只拿第一个——笔记本经常把"永远不报数据的触控板"排在"能用的 USB 鼠标"
前面，只认第一个的结果就是"明明有好设备，指针却不动"；(c) 上报**按键松开**，不再只报按下，
以免 guest 里按键卡住变成一直拖拽；(d) 新增内置命令 `MOUSE`：先列出固件发布了哪些指针协议，
再在**不经过模拟机**的情况下按秒打印固件真正给出的数据。十秒输出就能定位是哪一侧的问题。
老实说：固件从不发布的 I2C 触控板，UEFI 应用摸不到，PS/2 回退路径也看不见它。

1.9.1 让"ROM 自称的机器"与"模拟器实际模拟的机器"一致。以前有三处字节告诉所有老程序"这是
**8088 XT**"（`F000:FFFE` = `FEh`、ROM 日期 `11/08/82`、设备字第 14-15 位 = `00b`），
而模拟器其实在跑 80286 保护模式、386 指令集和 DPMI。现在这三处由 `machine_kind()` 一处生成：
默认是 **286 AT**（`FCh`、`11/15/85`、第 14-15 位 = `01b`、设备字 `4023h`），
`UEFIDOS_MACHINE=xt` 或 `=386` 可以换成别的身份。换成 AT 之后 Windows 1.01（桌面**和指针**）
与 1.04 仍然照常进桌面。

同一轮还把 Windows 2.03 的第一个故障钉死：`0E68:8733` 处 guest 用 `AX=0` 执行 `mov es,ax`，
紧接着 `rep movsb` 把 64 字节 WIN200.BIN 的 NE 头覆盖到 `0000:0000` 的中断向量表上
（`[lowmem-hit] IVT[0]=4E450501 after step 2831`）。每次运行都复现、与定时器周期无关，
而且现在 `cs_trap` 会把 IVT 一起打进日志，一行就能看出来。

1.8.1 是 U 盘这一轮。U 盘上的目录现在同时带**三个** Windows：`W101`、`W104`、`W203`，外加 `TOOLS\` 与一份
`README.TXT`，后者的重点回答"主板 BIOS 就是不认这根盘怎么办"——安全启动（Secure Boot）、只开 CSM/传统模式、
选错成传统启动项、Fast Boot 跳过 USB 枚举、前置 USB3 口、以及个别固件只认分区类型 `EFh`（EFI System）而不是 `0Ch`。
盘上的 `.BAT` 一律写成直线（`CD` 再 `WIN`），因为 shell 的批处理没有 `IF`，`GOTO` 也只是被跳过。
Windows **2.03** 这一轮把自己上一轮的结论纠正了：停机不是"DOS 返回了 0 段"，而是走模块链表时用到
`cs:[7CC4]`——内核自己用 `SS:SP` 算出来的段；而且它**不确定**（2824 / 3938 / 3950 步都可能，开任何 trace 就干脆不停），
所以剩下的线索在按墙钟节拍的定时器，而不是某条指令。细节见 [`docs/windows1x.md`](docs/windows1x.md) 第 40 轮。

1.8.0 是浮点这一轮。`D8h..DFh` 从前只解码 modrm 就扔掉（"没有协处理器的 8086"）；现在仿真器里是一套完整的软件
8087/80287/80387 —— 八个 80 位寄存器按硬件原样保存（显式整数位，所以 `FSTP tbyte` / `FXAM` / `FSTENV` / `FNSAVE`
与 tag word 都精确），运算走宿主 `long double`（x86 上就是同一种 80 位格式，不丢精度），带真实的 tag word、环境区与保存区、
BCD、以及 387 扩展（FSIN/FCOS/FPATAN/F2XM1/FXTRACT/FCMOVcc/FUCOMI）。EFI 构建没有 libm，所以 sqrt、log2、2^x、
atan、sin/cos 全部在 `src/emu/emu.c` 里用级数加显式参数归约实现。FPU 会在 INT 11h 设备字、CPUID leaf 1 与 CR0.ET
三处宣告，`UEFIDOS_NOFPU=1` 可以再把它藏起来。细节见 [`docs/itest.md`](docs/itest.md) 的 "1.8.0 -- the 8087 (x87) sweep"。
1.6.0 是真机这一轮。**UEFI-DOS 与 Windows 1.01 现在能塞进一根普通 FAT32 U 盘** —— 不用安装、
不用 BIOS、不用引导器：固件直接跑 `EFI\BOOT\BOOTX64.EFI`，U 盘上其余文件就是 `C:`。
**`AUTOBANC.COM`（autobanch）用来测它所在的那台机器**：八项负载各测满一秒（ALU、`mul`、`div`、
块拷贝/填充/读取、`INT 21h` 调用开销、磁盘读），另外打印 DOS 版本、显示模式、常规内存，以及用定时器
芯片反推出来的 BIOS tick 频率。要计时就得有钟，所以这一轮还**模拟了 8253 定时器可读的那一半**：
通道 0 的 1.193182 MHz 计数器在 `out 43h,0` 时锁存、`in 40h` 读回高低字节；只靠 BIOS tick 的话
分辨率只有 55 ms，而且它的频率是由墙钟调速环不断重估的 —— 早期版本的 autobanch 因此出现同一份程序
两次跑差 20 倍的读数。做这个工具顺带修掉三处：BIOS 数据区不再把常规内存报成 **128 KB**
（有一行把 `0040:0013` 的**高字节**清零了，所有直接读 BDA 的程序都以为只有四分之一的内存）、
`INT 11h`/`INT 12h` 现在真的会派发（原来会掉进“未知中断→停机”），以及 Windows 宿主测试器改用
`QueryPerformanceCounter`（原来用 15.6 ms 粒度的 `GetTickCount64`，害得调速环把客户机时间跑快约 30%）。
另外 shell 现在能在提示符下直接跑 `名字.BAT`，所以 U 盘上可以只打 `WIN1`、`BENCH`。
真机上的鼠标/彩色/分辨率结论见第 38 轮。

当前版本 **1.5.1** —— 32 项自动化检查全部通过（Windows 宿主测试器，以及 QEMU + OVMF
的 x86_64 与 IA32 实机启动）；另有 2 项只有在提供真实 MS-DOS 2.11 / MS-DOS 5 软盘镜像时
才运行（`UEFIDOS_DOS211`、`UEFIDOS_DOS5`），默认跳过。

1.5.1 补上了 Windows 1.04 唯一还缺的那一件：**鼠标能动**。1.04 的 `MOUSE.DRV` 不只
核对总线鼠标的签名，接下来还会把卡上的控制寄存器（端口 `23Eh`）连读一万次，只要两次
读数没差异就判定“卡不在”。我们原先让该端口回显驱动刚写进去的字节，读数因此永不变，
1.04 便不装中断处理程序：桌面出来了，却没有指针。现在这个端口按真实卡的方式应答
（返回寄存器本身，低四位由卡在应答时置位，bit0 是中断锁存），读数序列变成
`0Eh, 0Fh, 0Fh, ...`，探测通过，1.04 挂上 IRQ 5 并从半字节寄存器里取出位移包——
**1.04 桌面上出现了会动的指针**，用脚本双击 `CALENDAR.EXE` 那一行还能把程序真正启动起来
（Calendar 带着自己的菜单栏和整点列表出现）。Windows 1.01 跑同样的探测、同样通过，指针照旧工作。
帧图、端口跟踪与探测的汇编都在 `docs/windows1x.md` 第 37 轮。

1.5.0 是 Windows 1.04 / 2.03 的一轮。**Windows 1.04 现在能完整跑出桌面**：满屏
4:3、带完整文件列表（QEMU + OVMF 截图见 `docs/windows1x.md` 第 36 轮）。最后缺的那一块
并不是 DOS 的缺陷，而是 DOS 版本号：DOS 报 4.00 时 1.04 拒绝启动，所以树里必须带上
`SETVER WIN.COM 3.30` / `SETVER WIN100.BIN 3.30` / `SETVER MSDOS.EXE 3.30`
（`run_win1x.ps1` 为 Windows 1.x 写 `AUTOEXEC.BAT` 时就是这么写的）。**设备名现在是真正的
DOS 设备**：`CON`、`NUL`、`PRN`、`AUX`、`COM1..4`、`LPT1..3`、`CLOCK$` 在查目录之前、
并且在任何目录里都能解析——Windows 2.03 初始化时要连开五次 `CON`，开不出来就放弃。
**Windows 2.03 能装完**：把 `SETUP.INF` 里 IBM PC/XT/AT 的显示驱动从 `egahires.drv`
改成 `cga.drv` 后，SETUP 会链出 CGA 内核（`WIN200.BIN` 220,160 字节、
`WIN200.OVL` 267,856 字节），拷完全部文件并写出 `WIN.COM`。但运行它仍停在 logo 之后：
内核的 DOS 结构扫描返回失败，于是打印 "Incorrect DOS version: 3.30" 并以退出码 1 结束
（那个 3.30 正是 DOS 的应答，说明探针扫的是内存结构而不是版本号）。完整走查与剩下两条
线索见 `docs/windows1x.md` 第 36 轮。

1.4.0 是 Windows 1.04 的一轮。**Windows 1.04 现在能到桌面**：先前它在标题栏之后
以除零崩溃，根源是 DOS 把 `CON` 报成了块设备（`INT 21h AH=44h AL=08h`），于是它的
控制台初始化得到一个宽度为零的窗口，文本渲染器随即除以零。`AH=44h` 按 DOS 正确应答
之后，1.04 能枚举目录、读取文件并画出 MS-DOS Executive。**Windows 2.03 的 SETUP**
也通过了复制阶段：路径里缺少目录时我们报的是“文件不存在”而不是 DOS 的 3 号错误
（路径不存在），于是 SETUP 创建 `WIN.COM` 时落到驱动器根目录并报“磁盘已满”。细节见
[docs/windows1x.md](docs/windows1x.md)（第 35 轮）。

1.3.0 修掉了 Windows 1.01 会话里的最后一个缺陷：**关闭应用窗口会把整个
Windows 会话结束掉**（内核不打印任何东西、关掉 DOS 句柄，然后回到 `C:\WINDOWS>`）。
窗口管理本身没问题——是 DOS 告诉内核“整个进程要终止了”。三处 DOS 应答必须变成真正的
实现：`INT 21h AH=55h`（创建子 PSP）原来是个空壳，于是每个 Windows 任务记录都是未初始化
的内存；`AH=50h` 没有同步可交换数据区里的当前 PSP，而 Windows 1.x 正是从那里读取它；
`AH=4Ch` 直接停机，而不是跳到进程的终止地址继续执行。现在关闭计算器会回到带完整目录
列表的 MS-DOS Executive。细节见 [docs/windows1x.md](docs/windows1x.md)（第 34 轮），
新增主机调试开关 `UEFIDOS_TRACE_TERM`、`UEFIDOS_TRACE_PSP55`、`UEFIDOS_DUMP_HALT`。

1.2.3 增加了一套**性能基准**：同一批八种负载分别在 16 位 DOS 虚拟机、原生 32 位镜像
和原生 64 位镜像里跑完全相同的字节数与校验和，从而直接比较三种执行方式的代价：
吃 CPU 的 DOS 代码比原生慢 180–1200 倍，一次 DOS API 调用约 2 微秒而原生约 1 纳秒；
而字符输出、文件读写、目录检索两边已经一样快，因为瓶颈在平台而不是客户机。
详见 [docs/benchmark.md](docs/benchmark.md) 与 `bench/`。同时把逐条指令环改为**宿主也默认关闭**
（`CONFIG.SYS` 写 `RINGLOG=ON`，或用 `UEFIDOS_RINGLOG=1` 环境变量打开），
并让 `INT 21h AH=2Ch` 返回真实的百分秒（原来恒为 0）。

1.2.2 是一次**性能**发行，针对 Windows 1.x 发卡的三处原因：

* 视频通路每帧都把整个 640x200 画面重画进 GOP 帧缓冲——鼠标动一个像素就要写
  4 MB。现在记录每一次 VRAM 写入落在哪一行、哪一段列，只重画那一段
  （`plat_video_gfx_show_dirty`）；`UEFIDOS_GFX_VERIFY=1` 会把每个增量帧与整帧
  展开逐像素比对，证明这条捷径没有留下残影；
* 原来按指令条数决定出帧（每 256K 步一帧），而客户机每秒跑 190 万步，等于
  140 ms 才刷新一次。现在按真实时间出帧（约 33 fps，画面没变就跳过），指针
  跟手而不是拖在后面；
* 中断向量还指着模拟器自己的 `IRET` 桩时，这条中断等于什么都没做，现在直接
  返回，不再一条条执行压栈、跳转、IRET。Windows 1.x 的空闲循环每秒要调几十万次
  `INT 28h`。

同一镜像在 QEMU + OVMF 上实测：**客户机指令速度 1.88M → 2.29M 条/秒**（+22%），
鼠标移动时**出帧 19 帧/秒**（旧版每 262144 条指令才刷一帧，在 188 万条/秒下
等于 7.2 帧/秒的上限，也就是 140 ms 一帧）。此外实模式地址翻译每次访存少一次函数调用，
固件事件泵的间隔由 8 ms 放宽到 16 ms。

1.2.1 修的是 8086 核心里 **`LAHF` 与 `SAHF` 写反了** —— `LAHF` 把 AH 写进标志位，
而不是把标志位读进 AH（`SAHF` 反过来），于是任何「`LAHF` 之后测标志」的程序看到的
都是垃圾。Turbo Link 3.01 的命令行扫描正是 `call get_char; lahf; je`，所以它一直
不认自己的参数表；两个指令摆正之后
`TLINK HELLO.OBJ,HELLO.EXE,,..\LIB\C0S.OBJ+..\LIB\CS.LIB` 链接出 6426 字节的
`HELLO.EXE` 并且**能跑**（`Hello from Turbo C++ 1.01 on UEFI-DOS`、
`Sum of squares 1..100 = 338350`、`malloc(4096) = ok`）。Turbo C++ 1.01 由此
全链路验证完成：编译、链接、运行。

1.2.0 是兼容性版本：又把三个真实 DOS 软件包从原版软盘镜像装起来跑通 —— **Forth-83 2.1.0**（块文件 `F83 SAMPLE.BLK`，输入 `2 3 + .` 得到 `5  ok`）、**Windows 1.01 演示幻灯片**（`PRESENT DEMO`，CGA 320×200 幻灯片）与 **Borland Turbo C++ 1.01**（编译器 `TCC -c HELLO.C` 生成 `HELLO.OBJ` 633 字节）。为此修了三处 DOS 约定：`005Ch`/`006Ch` 的 **PSP 默认 FCB** 现在从命令行解析（CP/M 时代的程序只从那里取文件名，否则 Forth-83 打印 `Open error in .`）、**扩展键**（F 键、方向键）按 MS-DOS 5.00 实测的方式交付（先读到 `AL=0`，下一次读到扫描码）、`INT 21h AH=37h`（读写开关字符）现在返回 `AL=0`、`DL='/'`，不再落到未处理的默认分支。Turbo Link 仍不认自己的命令行，链接是那个包唯一的未完成项（见 docs/compat.md）。

1.1.1 修的是 DOS 的 EXEC 命令行约定：调用方 `PSP:0080h..00FFh` 那 **128 字节
原样**复制给子进程（`WIN.COM` 的 `'XW'` 标记就藏在这里），且计数字节不含结尾 CR。
这两处对上之后，**Windows 1.01 能在 CGA 640×200 下把启动画面画出来**。

1.1.0 补的是「实模式 GUI 需要的硬件」：`INT 10h` 现在支持 **CGA 模式 4/5/6**
（`B800` 的奇偶场交错位图，`AH=0Bh` 与 `3D8h`/`3D9h` 端口选择调色板），有了完整的
**`INT 33h` 鼠标驱动**（带 i8042 PS/2 直读回退，以及 23Ch-23Fh 的 Microsoft 总线鼠标卡，Windows 1.x 的驱动只用后者、从不调用 INT 33h）（底层是固件的 `EFI_SIMPLE_POINTER_PROTOCOL`，指针由模拟器画进
帧缓冲），并且模拟器终于会**注入硬件中断** —— 18.2 Hz 的 `INT 8`，以及带 `60h` 端口
扫描码锁存的 `INT 9`：实模式 Windows 自己接管键盘与定时器中断，根本不读 BIOS 键盘缓冲。
`HLT` 变成「空转一步」，所以 `sti; hlt` 消息循环能正常等待；`0040:006C` 的 BIOS 计时
计数器也开始走。

为此还加了一个 DOS 层特性：**`SETVER`**（按程序设置 DOS 版本）。UEFI-DOS 报告的是
MS-DOS 4.00，而 Windows 1.x 遇到高于 3.x 的版本就拒绝启动，所以
`SETVER WIN.COM 3.30`（命令行或 `CONFIG.SYS`）是逃生口，而不是把所有人的版本降下去。
有了它，**Windows 1.01 整个发行版能装完，MS-DOS Executive 桌面能画出来**。
桌面起来之后怎么用（鼠标、双击、菜单、自带程序、退出）见
[`docs/windows1x-guide.md`](docs/windows1x-guide.md)；
内核这一路的反汇编、参考机对照和仍未解决的部分见
[`docs/windows1x.md`](docs/windows1x.md)；它为什么快、为什么慢、怎么测、怎么调，见
[`docs/performance.md`](docs/performance.md)。

## 立刻跑起来（不需要编译器）

[**下载 `UEFI-DOS-1.5.1.zip`**](https://github.com/lzyAA5A/uefi-dos/releases/latest/download/UEFI-DOS-1.5.1.zip)
（240 KB）——里面是可直接启动的 64 MB 镜像加一个启动器：

1. 先装 Windows 版 QEMU（它自带 OVMF 固件）：
   `winget install SoftwareFreedomConservancy.QEMU`
2. 解压后双击 **`start.bat`** —— UEFI-DOS 直接启动，跑完演示程序后停在 `C:\>` 提示符。

同一个镜像也可以写到 U 盘（Rufus 选 *DD 镜像* 模式，或 Linux 下 `dd`），
在真实 UEFI 机器上启动；镜像里同时有 `EFI/BOOT/BOOTX64.EFI` 与 `BOOTIA32.EFI`。
`make_release.ps1` 可以从源码重新生成这个发布包。

## 功能状态

**最新（1.16.8）—— SMOOTH 不再吃掉指针、文字和菜单高亮。** Windows 2.10 的 Executive 是**双色**帧，而 1.16.6 的彩色规则「纸 = 出现最多的两种颜色」把白色文字、反显菜单高亮（弹窗被抹平了，看上去就是「按键没反应」）和黑白画的 12x12 箭头一起平均进背景——真机上就是指针凭空消失。两种颜色相同时，颜色分不开墨与纸，但**纹理**能：2.10 桌面帧实测，一个 8 像素纸掩码被 28000 个格子里的 17539 个使用、它的另一行配对掩码又被 4139 个使用（这就是抖动），而字形笔画、高亮块、指针产生的掩码整帧别处都没有。现在双色帧只抹平「掩码是它自己的重复掩码」的格子（≥5% 格子、最多四个、绝不含实心格），于是整帧 77% 变平而画在上面的东西保持锐利；带彩色的帧继续走颜色规则。另外模拟器现在通过新的 `plat_gfx_keep_rect()` 声明箭头所在的矩形，平台对它保持逐像素不做平滑，任何规则都不可能再把光标吃掉。itest 96 passed / 0 failed。1.16.7 —— SMOOTH 在增量重绘下根本没生效。**
**最新（1.16.7）—— SMOOTH 在增量重绘下根本没生效。** `plat_video_gfx_show_dirty()` 里两个缺陷：平滑行缓存只是一个没有行号的标志位，脏矩形重绘（真机几乎每次都是）会把**第一条脏行**的色调套到后面所有行上；而整帧的「纸色对」只在**整帧**更新时测量过，`SMOOTH ON` 却是在 shell 里后来才敲的，于是纸色一直是未知的 0 色，代码走进双色分支、用「重复格子」规则去处理一个彩色帧——这正是「开了平滑还是条纹，只不过变成黑白」。2.03 与 2.10 都受影响。现在缓存带上来源行号、纸色在第一次平滑时按需测量、`plat_gfx_smooth()` 切换时丢弃旧测量。主机测试dump的是整帧，所以复现不出来。itest 96 passed / 0 failed。
**最新（1.16.6）—— SMOOTH 现在抹平它自己所在的那个抖动格子。** 1.16.5 只在*相邻*格子是纯纸时才抹平，可 2.03 真实的桌面帧里根本没有纯纸的 8x8 块（实测：8x8 均匀度 0%，2x2 均匀度 39%），于是规则几乎不生效，`SMOOTH ON` 看上去还是条纹。新规则按 8 像素格子走：只有当这个格子里**两种纸色都有**（也就是抖动）时，才把其中的纸像素抹成整帧的加权平均色调；整格只有一种纸色的地方是真白或真黑（窗口边框、菜单栏、驱动器图标），原样保留。内容颜色一律不动：2.03 的纸变成统一的 147 灰（占整帧 87%），文件列表的橙色、浅洋红、黄色全部保住。2.10 与 1.01/1.04 走双色分支，完全不变。另外修掉一个越界写：`mouse_reset_all()` 里循环嵌套导致下标跑到 `2*MOUSE_MAX_DEV`，把五个数组各写越界一个元素（EFI 构建时的警告早就指出了）。关于 2.03 的彩色：它编程的调色板只有八个暖色、**没有灰**，所以界面里所有「浅灰」都是黑白抖动，这是 EGA 上真实的 2.03，不是模拟器的问题。itest 96 passed / 0 failed。
**最新（1.16.5）—— SMOOTH 现在知道「纸」是什么了：一对颜色。** 2.03 的真实桌面帧只用五个颜色：白色 52.2% 与黑色 37.0%（这两色就是纸的抖动）、橙色 7.9%（文件名）、品红 1.6%、黄色 1.3%（滚动条）。现在 SMOOTH 取整帧出现最多的**两种颜色**（按 RGB 统计而不是按调色板索引：多个索引映射同一个 RGB，按索引统计会漏掉一半抖动），只把这两种颜色压成它们的加权平均；其它颜色原样输出，一个字形像素都不会丢。只有当相邻格子是「纯纸格」时才压平，这条闸门让 2.10 的纯黑窗口体继续走旧的「重复格子」规则，也让 Windows 1.01/1.04 的画面逐字节不变。2.03：背景变成平灰，橙色文件列表仍然可见。
**最新（1.16.4）—— 一只鼠标只有一只手：触摸板不再带歪指针。** 笔记本固件通常把触摸板发布成绝对坐标设备、把有线鼠标发布成相对坐标设备，两者描述的是同一只手；原来的代码只要相对设备在某一次轮询里没动，就让绝对设备接手，表现出来就是指针乱晃。现在绝对设备只有在**相对设备连续半秒没动**（`REL_HOLD_POLLS` = 250 次轮询）时才说话，绝对坐标里不足 2 个 count 的抖动直接丢弃，单轴补齐只允许从**当下还在动**的设备借轴，单次轮询上限从 96 count 降到 32。shell 的 `MOUSE` 命令会打印当前由哪一类设备驱动（`source: relative ...`）。只有单一设备的机器行为不变：itest 96 passed / 0 failed。
**最新（1.16.3）—— SMOOTH 现在真的抹平了它该抹平的那个格子。** Windows 1.x/2.x 的灰色是用 8 像素的格子抖出来的（2.03 一行读出来是 `#.#.#.#.###..######..######..`），所以 1.16.0 的 2x2 平均只是把周期 8 的花纹变成更粗的花纹，真机上 `SMOOTH ON` 依旧有条纹。现在 SMOOTH 按 8 像素格子扫描整帧，只在格子**重复**时（第 c 格与第 c+1 格在两行上都逐像素相同）把整格压成平均色调；其它内容（文字、图标、指针、边框）原样输出，笔画保持锐利。Windows 1.01/1.04 不受影响（它们画的是实心填充，没有重复格子），2.10 的 Executive 现在完全干净，2.03 的背景从条纹变成平灰。宿主程序在 `UEFIDOS_SMOOTH=1` 时用同一套规则，`UEFIDOS_GFX_DUMP` 出的帧就等于面板上看到的样子。2.03 剩下的噪点是另一个问题：它的显示驱动只有两色，每一块填充都必须抖。
**最新（1.16.2）—— Windows/286 2.10 能进桌面了，以及挡在它前面的两个 DOS 缺陷。**
1988 年那套四张盘的 Windows/286 现在能到 MS-DOS Executive，分辨率为
**EGA 640x350，文字清晰可读**（`build/v210_00005.png`），连 2.03 的驱动都没做到过。过程中修了两个真问题：
第一，`INT 21h AH=44h AL=08h`（这个盘是不是固定盘）一直把 `BX` 当**句柄**解析，而
Windows 的 SETUP 是拿 `BL` 当盘号从 `C:` 扫到 `Z:`，于是每个盘都回答"可移动盘"，
SETUP 直接报 `Setup could not find a hard disk drive on your system` 退出；现在按规范
实现（`BL` 是盘号，`AX=1` 固定盘 / `0` 可移动），未挂载的盘号仍回落到旧的句柄答案，
以免破坏 Windows 1.04 的设备表探测。第二，越跑越远的执行陷阱不允许在 `FFFE:xxxx`
执行代码，但那是高端内存区（HMA）：Windows/286 先向我们的 XMS 驱动申请 HMA
（`INT 2Fh AX=4300h/4310h`、`INT E1h AH=01h`），然后在 `call far FFFE:xxxx`
（线性 `10BF3B`）里跑内核；现在 A20 打开且 HMA 已分配时 `CS >= FFF0` 被放行。
U 盘新增 `W210\` 与 `WIN210.BAT`（`SMOOTH ON`、`CD \W210`、`WIN`，不需要 SETVER，
2.10 认 4.00），测试框架的 `UEFIDOS_KBD_GUARD` 支持逗号列表并循环发送
（`'ENTER,C'`：SETUP 最后一屏要 `C`，前面每屏都要 `ENTER`），`WIN203.BAT` 也改成自己开平滑。
一个值得知道的实测结论：2.10 **从不打开**任何 `.DRV` / `.FON`，显示代码在 `WIN200.OVL` 里，
所有像素都用写模式 0 + 映射掩码 `0Fh` 写，所以桌面只能是两色，`WIN.INI` 的 `[colors]` 完全不生效
（故意写一套离谱配色，画面字节完全一样）；剩下的抖动图案正是 `SMOOTH` 能抹平的部分。

**最新（1.16.0）—— Windows 2.03 的抖动，以及一个把它抹平的开关。** 上一轮停在「2.03 的每一块填充都是抖动花纹」上。这一轮先测它到底在看什么，答案是**什么都不看**：整轮运行里视频寄存器（`3C0`-`3CF`、`3D4`-`3DF`）一次读都没有，从不编程 CRTC，也从不编程属性控制器——只写时序器（map mask `0Fh`）和图形控制器（22509 次写模式/位掩码），调色板走 `INT 10h AX=1002h`。显示驱动通常会读的 BIOS 数据字节（`0040:0085` 字符高度、`0040:0087` 视频标志）和 `INT 10h AH=12h BL=10h`「取 EGA 配置」的答复也全部扫过（六个标志值、三种字符高度、四种 `CX`，含单色 `BH=1`）：每一种组合都产生**逐字节相同**的画面。于是「它以为自己是哪种卡」只能由驱动本体回答——安装里的 `WIN200.OVL`（272528 字节）内含 `DISPLAY : 133, 96, 72 : EGA (more than 64K) with Enhanced Color Display`，即 EGA **彩色**驱动；另有一份 267856 字节的 `WIN200.OVL` 内含 CGA 性格。也就是说这些 50% 花纹是 2.03 自己的彩色驱动要求的——早期 Windows 本来就用抖动来表示颜色，640x350 的 CRT 会把它们平均成灰色，而 4 倍最近邻放大只能看到条纹。所以这一轮加了 **`SMOOTH`**：`CONFIG.SYS` 里 `SMOOTH=ON`，或在命令行敲 `SMOOTH ON`，放大时把每个像素与右、下邻居做 2x2 平均，抖动变成平灰，桌面回到 1987 年那台显示器上的样子。默认关闭（文字保持锐利），Windows 1.01 / 1.04 不受影响。这一轮还带来视频寄存器计数器（`UEFIDOS_TRACE_VID`）、三个覆盖开关（`UEFIDOS_BDA85`、`UEFIDOS_BDA87`、`UEFIDOS_EGA12`）、U 盘 `AUTOEXEC.BAT` 里的 `SETVER WIN200.BIN 3.30`，以及不再声称 2.03 卡在加载器的 `README.TXT`。

**最新（1.15.6）—— 那张越界读的调色板表。** EGA 的属性调色板寄存器存的是**六位颜色**（每个枪两位），而 `emu.c` 拿它去索引只有十六项的 CGA 表：15 以上的每个寄存器都读到数组后面 141 字节，显示出任何一个调色板里都不存在的颜色。Windows 2.03 用 `INT 10h AX=1002h` 一次性编程十六个寄存器，所以它的**十五种颜色全部来自越界读**——前几轮那个「洋红色一锅粥」的桌面是这个 bug，不是 Windows。现在按硬件语义解码（每个枪 0 / 21 / 42 / 63），顺带把标准 EGA BIOS 调色板还原得一模一样。猜驱动的写模式已经花掉两轮，所以这一轮把终结猜测的仪器也做出来了：`tools/egatest.asm` → `TOOLS\EGATEST.COM`，472 字节，用写模式 2 画十六条色带、写模式 0 画一整条实心带、写模式 2 加位掩码 `F0h` 画梳齿、再用写模式 1（锁存器拷贝）复制一条，调色板走 `INT 10h AX=1002h` 的标准表。四种图案全部与设计一致，所以卡是忠实的，2.03 画出来的就是它自己要求的东西：它的显示代码用色号 0/15 的抖动填满屏幕（`86h`、`E0h`、`AAh`，写模式 0，map mask `0Fh`），字形则是逐位画（写模式 2、数据 `08h`、位掩码 `10h`）。Windows 1.01 这次逐个应用试过：Executive、Clock、Paint、Cardfile、Calculator 以及「`Cannot run ROMAN.FON`」对话框都能正常打开和渲染。另记一条测试细节：host 版现在六秒就能跑 200M 步，`UEFIDOS_MOUSE_WAIT` 要用 ~4000 毫秒而不是 9000——用旧值时整串点击都在模拟器已经停机之后才到，看起来就像「鼠标又坏了」。

**最新（1.15.5）—— 2.03 到底问了视频 BIOS 什么，又从来没问什么。** 新增 host 开关 `UEFIDOS_TRACE_VID=1`，把每次视频 BIOS 调用前后的寄存器都打出来；一次完整的 2.03 启动只有八条有意义的调用：取模式、为开机画面设模式 6、取模式、`AH=12h BL=10h`（取 EGA 配置）、取模式、设模式 10h、取模式。顺手补上三个真缺口：`AH=12h BL=10h` 以前回答的是「彩色显示、**0 KB** 显存」，而 2.03 的驱动对那个答案做 `and bl,3 / cmp bl,3`，现在回答 256 KB 加 EGA 特性位；`AH=10h` 以前只有 DAC 子功能，`AL=00` 还被当成 DAC 写，现在调色板寄存器按硬件语义编程（`AL=00/01/02/03/07/08/17`，十六个属性寄存器初值是真实 BIOS 在 350 行模式下留下的那组值）；读属性控制器以前硬返回 0，现在跟着 index/data 触发器走。平面存储追踪新增两个过滤器——`UEFIDOS_TRACE_EGA_SKIP=<n>` 与 `UEFIDOS_TRACE_EGA_DIFF=1`——这才第一次看到「画」而不是那 32768 次填空，而画的全是抖动：`86`、`AA`/`55`、`84`、`E7`、`E0`，写模式 0/2、map mask `0Fh`，四个平面拿到同一个字节，所以合成色号只可能是 0 或 15。再用干净镜像做文件调用追踪，才看清以往为什么怎么改都没用：2.03 只打开 `WIN200.BIN`、五个 `CON`、`WIN200.OVL` 和 `WIN.INI`，**从来没打开过任何一个 .DRV 或 .FON**——它用的是自己覆盖模块里带的那份驱动，而这棵树是手工拼的、不是 SETUP 装出来的。真跑 SETUP 的路子已经摸出来了（`DOWN,DOWN,DOWN,ENTER` 选硬盘安装、介质放 `C:\SETUP` 并把 `[harddisk]` 改成指向它、装出来的 `WIN.COM` 是 10028 B 而不是介质上的 6990 B），但安装还卡在打印机那一屏并死在一个段陷阱里，这是下一步要收尾的事。Windows 1.01 与 1.04 完全没受影响，MS-DOS Executive 依旧画得好好的。

**最新（1.15.4）—— EGA 关不掉，而且它的画法就是一个字节。** 把 EGA 性格藏起来（`UEFIDOS_NOEGA=1`）之后，Windows 2.03 对任何显存什么都不写——A0000、B0000、B8000 全都是空的，而且再也没有设置过图形模式，所以这套介质离不开 EGA 卡，不存在「退回 CGA 就好」的退路。新增 host 开关 `UEFIDOS_TRACE_EGA=<n>`，按顺序打印前 n 次平面存储及其全部寄存器状态（写模式、位掩码、map mask、set/reset、循环/ALU、四个锁存器）。2.03 启动的头 3000 次存储里有 2990 次是同一个组合 `wm=0 bm=FF mm=F v=86`：驱动把整整 32KB 的显存孔一次写满 `86h`、四个平面同时写，等于黑白之间 3/8 的点阵抖动——正是照片上那层细密网点。所以网点是驱动自己画上去的，不是我们丢了存储；剩下的缺陷在随后画文字的那条路径上，这是下一步要追的。

**最新（1.15.3）—— Windows 2.03 根本没有 SYSTEM.INI。** 第 64-65 轮一直在用换显示驱动、改写 `SYSTEM.INI`、甚至删掉 `SYSTEM.INI` 的办法去修 2.03 的花屏，一条文件调用追踪把这条路整个否掉了：2.03 启动时只打开 `WIN200.BIN`、五个 `CON` 句柄、`WIN200.OVL`（三次）和 `WIN.INI` —— 没有 `SYSTEM.INI`，没有 `DISPLAY.DRV`，没有 `KERNEL.EXE`/`GDI.EXE`/`USER.EXE`，没有 `FONTS.FON`，FCB 调用为零。把 2.03 的每个二进制都扫一遍也找不到 `EGAHIRES`、`EGALORES`、`EGAHIBW`、`CGA.DRV` 任何一个字符串，只有泛用的 `DISPLAY`：这套介质是**内核与驱动合并在 `WIN200.OVL` 里**的版本，唯一读的配置文件是 `WIN.INI`。所以花屏只能在模拟器的 EGA 模型里修，改 Windows 的文件集永远没用。顺着这条线还查清了 SETUP「从来跑不通」的原因：它的第一屏是四选一菜单，默认项是 1.2MB **软盘**安装，我们此前每一次 ENTER 都是在回答「装到 A:」（`[i21] open mode=2 "A:WIN.COM" -> FAIL err=15`）。按 `DOWN,DOWN,DOWN,ENTER` 才选到「Install on a hard disk」；而 SETUP 拒绝装配到它自己所在的目录，所以介质要放在 `C:\SETUP`、目标是 `C:\WINDOWS`；再加上把 `SETUP.INF` 的 `[harddisk]` 写成 `(1..9 = "c:\setup\")`，九张安装盘就都从硬盘读，不再要 A:。这三件事齐了 SETUP 才真正走完安装流程（目录确认屏、`Confirm your choice`、打印机列表）。新增诊断：`UEFIDOS_TRACE_FILES=1` 追踪每个 `AH=3Dh` 打开、`AH=3Ch` 创建和每个 FCB 打开（`src/emu/fcb.c`）；`tools/mk203src.ps1` 负责搭建 SETUP 的源目录树并改写 `[harddisk]`。

**最新（1.15.2）—— 不猜了，直接量 EGA 卡。** 2.03 现在能画出可读的 640x350 桌面（菜单栏、`C:\WINDOWS` 行、六列条目、滚动条），但整屏仍有一层细密网点。逐帧转储说明问题不在哪：属性控制器**从未被写过**（`3C0` 写 = 0，`3DA` 读 = 0），CRTC 从未被写过，序列器只有 map mask、图形控制器只有写模式；约 14 万次存储覆盖全部 350 行，填充用位掩码 `FFh`、字形用 `F8h` 一类部分掩码；8 倍放大证明像素映射是对的（真棋盘、字形 bit 7 在最左）。所以图案就是驱动写下的内容。驱动选择用三种方法钉住：删掉 `display.drv` 2.03 退回 640x200 且什么都不画；改指 `egahibw.drv` 仍是模式 10h 但画面明显更整齐；指向不存在的文件毫无变化，因为它回落到内建默认表。新增 host 开关 `UEFIDOS_NOEGA`，以及逐帧 `masks`/`ac`/存储直方图。QEMU 的鼠标改用真正的 `WaitForEvent` 事件循环泵（每八次轮询一次，且仅在从未有过移动时）——本机 QEMU 的 QMP 注入无法定位 usb-mouse 设备，因此无法在那里确认。

**最新（1.15.1）—— 像素掩码，以及给 2.03 换上真正的 EGA 驱动。** 1.15.0 的四个平面寻址已经对了，合成却错了：图形控制器的位掩码是**目标端**掩码，1.15.0 把它当成数据掩码（`src &= bitmask`），于是被掩掉的像素变成黑色，而不是保留原内容。`EGAHIRES.DRV` 画字恰好就这么用——写模式 2、map mask `0Fh`、位掩码 `F8h`/`00h`、每个字形一个字节——于是字形被压成八个实心像素块。现在写通路按硬件顺序：先数据循环移位、再 ALU 功能、最后逐平面 `plane = (old & ~mask) | (result & mask)`（写模式 1 也照此处理）。行跨距改为读 CRTC 偏移寄存器，不再假定 80 字节。`tools/mk203.ps1` 安装 `EGAHIRES.DRV`（640x350x16）而不再是 `CGA.DRV`，所以 Windows 2.03 现在用十六色画它的 MS-DOS Executive：菜单栏、`C:\WINDOWS` 路径行、六列文件条目、滚动条。未解决：桌面底纹呈细竖条而不是均匀网点，且没有真机 EGA 的参考截图可比对。

**最新（1.15.0）—— Windows 2.03 其实一直在跑：缺的是 EGA。** 2.03 启动画面之后那片
空白不是卡死。内核活着，正在画它的 MS-DOS Executive，只是它设了 **EGA 10h（640x350x16）**，
而模拟器没有 EGA：模式设置落到文字模式那条路，之后所有写 `A0000` 的字节都进了普通内存，
四个颜色平面互相覆盖。把那段内存按 640x350、每像素一位渲染出来，就是六列的文件列表。
现在 UEFI-DOS 补上了平面显存：`A0000` 后四个 64 KB 平面、序列器的 map mask、图形控制器
（set/reset、enable、数据循环移位、ALU 功能选择、读平面选择、写模式、位掩码）、四个锁存器
与写模式 1、属性控制器的调色板，以及 `0Dh`-`12h` 一直到 640x480 的渲染。2.03 现在能设
10h 模式、画出 640x350 桌面，也不再出现原来的装载器陷阱；菜单栏文字清晰可读，窗口正文的
字形纵向间距还不对，这是下一轮的事。Windows 1.01 / 1.04 不受影响（CGA 那条路没动）。

**最新（1.14.3）—— Windows 2.03 不再崩溃。** 少的是一条内存块规则和一条装载几何：
MZ 头的 `minalloc`/`maxalloc` 被忽略（每个 EXE 都被塞满整台机器的内存，`PSP:0002`
于是说「我有 640 KB」），而且 EXE 映像装在块底而不是贴着块顶——后者才是参考 MS-DOS 5
运行里看到的几何，`EXECHIGH=ON` 早就实现过。两处修好后，2.03 拿到了那个一直返回 0
的分配（正是它让模块装载器把中断向量表写烂），画出启动画面，并进入 Windows 的空闲循环。
剩下的问题：桌面还没画出来，启动画面的文字有错位（指向我们对 CGA 640x200 双 bank
布局的模拟，而不是 Windows 本身）。1.01 与 1.04 仍然能到桌面；`--itest` 96 项通过。

**最新（1.14.2）—— 固件枚举得到、却从来不喂数据的鼠标。** 在虚拟机里指针完全不动，键盘却正常；
在那台虚拟机里跑诊断命令，四行输出就把话说清了：`SimplePointer` 与 `AbsolutePointer` 都在，
`GetState` 成功调用 3294 次，却一次都没有状态可报。由此改了两件事：`plat_mouse_poll()` 每次轮询
顺手把固件事件泵一下（一个 2 ms 定时器 + 一次 `RestoreTPL(RaiseTPL(TPL_HIGH_LEVEL))`），因为固件
输入驱动是在 `TPL_CALLBACK` 的回调里产数据的，而那种回调只有 TPL 降下来才会跑——一个从不离开自己
循环的程序永远不给它机会；另外绝对指针路径不再因为 Mode 范围不可用就把整台设备丢掉，按键先记账，
坐标差退化为「一计数 = 一半计数」。诚实范围：QEMU 那套脚本根本没法把移动注入到这只鼠标上
（QMP 的 `input-send-event` 默认发给当前控制台，指名设备又报 `DeviceNotFound`），所以虚拟机里的
指针到底动没动，得由虚拟机自己判定。

**最新（1.14.1）—— 没人发的那条断码。** Windows 1.01 记事本里按一下方向下键会滚很多行，
毛病在我们这边：程序自己挂 INT 9（Windows 1.x/2.x 的键盘驱动就是）时，我们按硬件方式交付扫描码，
却**从不发断码**（`scan | 0x80`）。固件只报按下事件——`EFI_SIMPLE_TEXT_INPUT` 没有释放事件——
而 Windows 驱动会一直按打字机速率重复，直到收到断码，所以每次按键看起来都像被一直按住。
现在 `emu_kbd_pump()` 同时入队通码与断码（8 字节 FIFO），IRQ1 一次中断只锁存一个字节、
第二个保持待发，靠 8259 的 ISR 位保证顺序，驱动永远先读到通码再读到断码。
BIOS 缓冲区那条路（命令解释器、所有不挂 INT 9 的 DOS 程序）完全没动。
用新增的 `UEFIDOS_TRACE_KBD=1` 验证：客方处理程序 `1607:01A1` 依次读到 `50`、`D0`，每个脚本按键正好一次。

**最新（1.14.0）—— IPC，以及用来做除数的那个频率。** `BENCH64.EXE` 新增 **IPC** 段，
原生 API 也随之补上了它需要的频率：`cpu_info`（家族/型号/步进 + 额定与当前 MHz，
取自 `IA32_PERF_STATUS`）作为 `dosapi_services` 的**最后一个**成员（28 个函数指针里的第 27 个），
既有偏移一个都没动；`DOSAPI_VERSION` 升到 `0x0102u`（258），应用侧用
`api->version >= DOSAPI_VERSION` 把门，新 `BENCH64.EXE` 不会越过旧内核的表去调用。

测试本体是一条 **64 条指令的依赖链**（8 组 `add/xor/rol/add/sub/xor/ror/xor`，
`volatile` 内联汇编，每条都吃上一条的结果，CPU 无法把迭代重叠掉），在源码里点清、
又在两个二进制的 objdump 里逐条核对过。它在两种状态下各跑一秒：**light（turbo）**
先静默约 200 ms 再单线程跑；**loaded（sustained）**先烧约三秒本文件自己的内存/浮点循环
再跑同一段。每态打印 `instructions/s`、`clock at that moment`（窗口**结束**时采样，取稳态）
与三位小数的 `IPC`，末尾一行 `IPC drift (loaded/light)`。drift 接近 1.000 说明核心在频率
两端每周期执行的指令数相同；高频端明显低于 1.000 则说明加速态受**供给限制**（等缓存/预取）
而非受自身延迟限制。块外的循环开销在 i386 上每迭代 2 条、x86-64 上 6 条，
所以速率分别低估约 3% / 9%（代码注释里写明了）。拿不到 `RDMSR` 时整段只打印一行
`IPC  unavailable (no MSR access)`。

`BENCH64.EXE` 14130 → 16778 字节，`BENCH32.EXE` 14757 → 17918；EFI 构建重新回到零警告
（`plat_cpu_describe`/`plat_cpu_temp_c10` 曾有 4 个 `-Wsign-compare`、3 个
`-Wmisleading-indentation` 和 1 个 `-Wunused-variable`），`--itest` 96 通过 / 0 失败。

| 领域 | 状态 |
| --- | --- |
| UEFI 启动（x86_64） | 可用 — PE32+ `BOOTX64.EFI`，从磁盘启动项自动进入 |
| UEFI 启动（IA32） | 可用 — PE32 `BOOTIA32.EFI`，同一镜像同时携带两个文件 |
| 启动卷定位 | LoadedImage → `DeviceHandle` → `BlockIo` → MBR 分区（兼容无分区超级软盘） |
| FAT32 | 读 + 写（建/删/改名/建目录/删目录，簇分配与回收） |
| FAT12 / FAT16 | 读 + 写 |
| 软盘/磁盘镜像挂载 | `MOUNT A: IMAGE.IMG` 把 `C:` 上的镜像文件变成可读写驱动器 |
| 命令解释器 | `DIR CD MD RD DEL REN TYPE COPY CLS ECHO VER VOL DATE TIME PROMPT PATH SET MEM HELP APITEST MOUNT UNMOUNT CONFIG FCB DRIVES EXIT SHUTDOWN`、批处理、`AUTOEXEC.BAT` |
| DOS 内核 | 8.3 文件名（+ VFAT 长文件名）、按驱动器维护当前目录、DOS 错误码、**DOS 4.0 语义**（见下） |
| DOS 内部结构 | `AH=52h` 列表的列表里带**可遍历的 SFT 链**、`AH=5D06h`/`5D0Bh` **可换出数据区（SDA）**、`AH=34h` InDOS 标志指针、`AH=50h`/`51h` 当前 PSP，以及 `PSP:18h` 的**作业文件表**——Windows 1.x/2.x、DESQview 这类多任务环境按任务换出的正是这些结构 |
| 8086 模拟器 | 8086/80186 实模式解释器、16 MiB 模拟内存、PSP、IVT、带重定位的 `.COM` 与 MZ `.EXE` 加载器、8087 转义按 8086 空转处理 |
| INT 21h | 控制台、文件 I/O、查找首/次 + DTA、目录、日期时间、版本（4.00）、中断向量读写、IOCTL、句柄复制、PSP、内存桩、**EXEC（AH=4Bh）**、**AH=67h**、**AH=5Ch** 字节锁、**SHARE 模式**、**DOS 4.0 面：32h 52h 59h 5Ah 60h 63h 68h 6Ch** |
| FCB 调用族 | AH=0Fh 10h 11h 12h 13h 14h 15h 16h 17h 21h 22h 23h 27h 28h（`src/emu/fcb.c`） |
| INT 10h / 16h / 1Ah / 13h | 文本服务（置模式、光标、读写字符+属性、电传、窗口滚动）作用于模拟屏幕、支持扩展键的阻塞键盘、BIOS 计时、磁盘读/写/几何参数 |
| 显示（文本） | 模拟内存里的 80×25 彩色文本屏（`B800:0000`）：直接写显存和 `INT 10h` 输出都落在同一块屏上，再镜像到控制台（只重画变化的行） |
| 显示（图形） | `INT 10h AL=13h`（320×200×256）与 VESA VBE `4F00/4F01/4F02/4F03/4F05`（640×400、640×480、800×600，8 bpp）；调色板走 `INT 10h AX=1000h/1012h/1015h` 与端口 `3C7/3C8/3C9`；画面转成 GOP 像素格式后直接写固件帧缓冲，并按整数倍放大 —— 见 [`docs/graphics.md`](docs/graphics.md) |
| 盘符 | 固件发布的每个卷都会被挂载：启动卷 → `C:`，其余依次 `D:`、`E:`…（`DRIVES` 列出，只读介质会标注） |
| 长文件名 | 打开、`DIR` 与原生 API 都会解析 VFAT LFN 链；用长名建文件会写入 LFN 链并生成 8.3 别名，DOS 程序依旧只见别名 |
| 原生 32/64 位 API | `g_dosapi` 服务表 —— 操作与错误码与 INT 21h 完全一致，原生指针，同一份源码产出两种位宽的固件 |
| 16 位桥 | `exec16()` 下行调用（原生 → 实模式）与 `INT 2Fh AX=5544h` 上行调用（实模式 → 原生） |
| CGA 图形 | `INT 10h` 模式 4/5/6（320×200×4、640×200×2），`B800` 交错位图，`AH=0Bh` 与 `3D8h`/`3D9h` 端口选调色板与背景色 |
| 鼠标 | `INT 33h` 功能 0000h–0024h、事件回调与掩码（000Ch）、轮询固件指针，并把箭头画进帧缓冲 |
| 硬件中断 | 18.2 Hz 的 `INT 8` 与 `INT 9`（扫描码锁存到 `60h` 端口），只投递给客户自己装的处理程序；`0040:006C` 计时器在走 |
| 按程序版本覆盖 | `SETVER prog x.yy`（命令行）与 `SETVER=`（`CONFIG.SYS`）单独改变某个程序读到的 `INT 21h AH=30h` |
| 386 保护模式 | 实模式 → 保护模式切换、GDT/LDT 解析、带限长检查的隐藏段缓存、`MOV CRn`/`LGDT`/`LIDT`/`LLDT`/`CLTS`、32 位寻址（SIB）、`0F xx` 指令族、保护模式 IDT 分发 |
| DPMI 0.9 宿主 | `INT 2Fh AX=1687h` 引导、`INT 31h` 描述符/DOS 内存/实模式反射 —— 见 [`docs/protected-mode.md`](docs/protected-mode.md) |
| 内置工具 | `INFO CAL SUM HEX CLOCK` —— 由 `tools/make_tools.py` 生成的 16 位 `.COM` 程序 |
| 原生程序（SDK） | `RUN64 file.exe` 把自由式 PE32+/PE32 镜像映射进可执行内存、做基址重定位，然后在真 CPU 上调用 —— 见 [`docs/sdk-guide.md`](docs/sdk-guide.md) |
| 解释器测试 | `hosttest.exe --itest`：49 条字节流指令用例 —— 见 [`docs/itest.md`](docs/itest.md) |
| 构建方式 | PowerShell 脚本（Windows）、`make`（Linux/macOS/WSL）与 `Dockerfile` |

## 内置工具

五个小工具由 [`tools/make_tools.py`](tools/make_tools.py) 生成并打进 `build/UEFIDOS.img`。
它们都是为本项目从零手写的（MIT，与本仓库其余部分一致），所以镜像自带工具、
不含任何第三方二进制；而且它们走的是真正的 `INT 21h` 服务，而不是命令解释器自己的代码：

| 程序 | 作用 | 用到的 DOS 服务 |
| --- | --- | --- |
| `INFO` | 系统面板：DOS 版本、日期、时间、当前驱动器、当前目录、原生 API 版本与指针位宽 | `AH=30h, 2Ah, 2Ch, 19h, 47h`、`INT 2Fh AX=5544h` |
| `CAL` | 当前月份的日历（首日星期与闰年都正确） | `AH=2Ah`（星期）、控制台输出 |
| `SUM` | 命令行指定文件的字节数与 16 位校验和 | `AH=3Dh 42h 3Fh 3Eh`（打开/lseek/读/关） |
| `HEX` | 十六进制 + ASCII 转储，每行 16 字节 | 同一套句柄路径、命令行尾解析 |
| `CLOCK` | 实时 `HH:MM:SS` 时钟，按任意键退出 | `AH=2Ch, 0Bh, 08h`（取时间、查键、读键） |

```
C:\> INFO
=== UEFI-DOS system info ===
DOS version : 4.00
Date        : 2026-11-08
Time        : 13:58:09
Drive       : C:
Directory   : C:\
Native API  : 01/64-bit pointers

C:\> CAL

      November  2026
Su Mo Tu We Th Fr Sa
  1   2   3   4   5   6   7
  8   9  10  11  12  13  14
 15  16  17  18  19  20  21
 22  23  24  25  26  27  28
 29  30

C:\> SUM HELLO.TXT
HELLO.TXT: 15 bytes, checksum 0471
```

`CLOCK` 是交互式的，所以不放进 `AUTOEXEC.BAT`：在提示符下输入 `CLOCK`，
按任意键即回到命令行。

## 原生 32/64 位 API 与 16 位桥

同一套 DOS 服务有三条入口，语义完全一致：

| 调用方 | 入口 | 说明 |
| --- | --- | --- |
| 16 位 DOS 程序 | `INT 21h` | `src/emu/int21.c`，返回 DOS 可见错误码 |
| 原生 64 位代码 | `g_dosapi`（`src/api/dosapi.h`） | 同样的函数，原生指针与句柄 |
| 原生 32 位代码 | `g_dosapi`，同一张表 | `BOOTIA32.EFI` 链接同一份源码 |

`APITEST`（命令解释器内建命令，即原生代码调用自己的 API）端到端验证这条路径：

```
C:\> APITEST
APITEST: DOS version 4.00, native pointer size 8
APITEST: size 16, read 16 bytes: Hello UEFI-DOS!
APITEST: wrote 13 bytes to TMPAPI.TXT
APITEST: find '*.TXT' -> 1 file(s)
APITEST: cwd C:\
Hello from 8086 code!
APITEST: exec16 HELLO.COM -> 0 (16-bit program ran)
API-OK
```

服务表覆盖 INT 21h 的 AH=30h/3Ch/3Dh/3Eh/3Fh/40h/42h/41h/39h/3Ah/43h/3Bh/47h/
19h/0Eh/4Eh/4Fh/2Ah/2Ch 以及 INT 1Ah AH=00h，返回 DOS 错误码（0 成功、2 文件未找到、
3 路径未找到、5 拒绝访问、0x0B 格式错、0x27 磁盘满 …）。句柄是 `u16`，打开模式与
seek 的 whence 与 INT 21h 相同，`find_first`/`find_next` 回填的字段与 DTA 一致。

- **从 64/32 位落回 16 位**（`exec16`）：加载实模式 `.COM`/`.EXE`，在模拟 8086 上跑到
  结束并返回退出码；调用方状态被快照并在返回时恢复，因此原生代码可以把 DOS 程序当
  子程序用。
- **从 16 位升到原生**：兼容层把 `INT 2Fh AX=5544h` 路由进 `src/emu/int2f.c` ——
  `DX=1` 返回 `AX=0100h` 与 `BX` = 原生指针宽度（4 或 8），`DX=2` 打印原生横幅，
  `DX=3` 取 RTC 到 `ES:BX`，其余返回 `AX=FFFFh`。
- 外部 EFI 应用可在运行时获取服务表：镜像以 `UEFIDOS_API_GUID`
  （`55454449-2D44-4F53-4150-4900-000000000001`）安装一个 UEFI 配置表项，值为
  `dosapi_exports { version, pointer_size, services }` 记录。

## DOS 4.0 实模式语义

细节见 [`docs/dos4-semantics.md`](docs/dos4-semantics.md)，16 位代码的迁移坑见
[`docs/migration.md`](docs/migration.md)。

| 项 | 实现 |
| --- | --- |
| SHARE 兼容模式 | 每个句柄带 `share_mode` / `open_mode` / `psp` / `locks[8]`；DENY_RW/WRITE/READ/NONE 双向判定，`compat` 只在跨 PSP 时冲突 |
| `FILES=` | 默认 8（0..4 是设备，实际 3 个空闲）；`CONFIG.SYS` 的 `FILES=`/`FCBS=`/`LASTDRIVE=` 生效；超限报 DOS 错误 4；可用 `AH=67h` 修改 |
| FCB 调用族 | 无状态 FCB 层（每次调用重解析 8.3 名），14 个 AH 入口，记录缓冲区是 DTA |
| 字节锁 | `AH=5Ch AL=0/1`，重叠检测在句柄表内完成，冲突报错误 5 |
| FAT16 大卷 | 分配游标 + 空闲簇计数；`tools/mkfat16.py` 生成 32 MB / 1.9 GB 稀疏测试卷 |
| 文件大小 | DOS 调用里仍是 `u32` 大小/偏移（FAT32 格式上限 4 GB-1，已用 1.5 GB 文件实测）；`INT E0h` 提供 64 位偏移，再往上是切割文件（`NAME.001`…） |
| 报告版本 | `AH=30h` 返回 `AX=0x0004`（DOS 4.00），`VER` 显示同一级别；想报告别的版本改 `src/uefidos_config.h` 里的 `UEFIDOS_DOSVER_*` |
| 数据结构 | `AH=32h` 在保留 ROM 窗口里为每个已挂载盘生成一个 DPB；`AH=52h` 返回 list of lists，其 `+2` 指向该 DPB 链 |
| EXE 映像装载位置 | `CONFIG.SYS` 写 `EXECHIGH=ON` 时，EXE 映像贴着程序块的**顶端**装载（不再是 PSP 之后的默认位置）；`CONFIG` 显示当前模式，宿主测试器用 `UEFIDOS_EXEC_HIGH_IMAGE` |
| 指令速率日志 | `CONFIG.SYS` 写 `PERFLOG=ON`，每约 200 万条客户机指令往串口打一行 `[perf] steps=.. ms=.. ips=.. frames=..`：把「这个程序慢」拆成模拟器成本（`ips`）和程序自己画图的成本（`frames`） |
| 致命现场指令环 | `CONFIG.SYS` 写 `RINGLOG=ON` 保留致命退出（FatalExit、除零、死锁）时打印的逐条指令寄存器环（每条指令 13 个寄存器）。UEFI 与宿主测试器都默认关闭；宿主上可用环境变量 `UEFIDOS_RINGLOG=1` 临时打开 |
| 鼠标速度 | `CONFIG.SYS` 写 `MOUSESPEED=n` 设定模拟的 Microsoft 总线鼠标（Windows 1.x 用的那块卡）每上报 1 个计数需要多少个宿主计数：默认 2（两个宿主计数上报一次，即约 1 个 CGA 像素的位移），写 1 快一倍、写 4 更精细 |
| 错误上报 | `AH=59h` 把上次失败映射成 class / 建议动作 / locus 三元组（`2`→class 8、`5`/`21h`→class 3、`27h`→class 11、`50h`→class 12 …） |
| 扩展打开 | `AH=6Ch` 支持 DOS 的 action 位：打开已有 / 不存在则创建 / 覆盖已有，`AX` 返回句柄、`CX` 返回 `1`/`2`/`3`；`AH=68h` 提交 |
| 临时文件 | `AH=5Ah` 在指定目录下生成 `TMPxxxxx.TMP` 并带冲突重试，两个程序不会撞名 |
| truename / DBCS | `AH=60h` 规范化成 `C:\DIR\FILE.EXT`；`AH=63h` 返回 `AL=0`（单字节代码页） |

双路径一致性（`--phase46`）把同一操作分别走 `INT 21h` 与 `g_dosapi`，逐项断言：
句柄有效、字节数相同、seek 位置相同、读回内容逐字节相同、错误码相同
（文件不存在 → 2，删除只读文件 → 5）。

## 保护模式与 DPMI

16 位程序可以掉进 386 保护模式跑平坦 32 位代码，32 位客户也能通过内置 DPMI 宿主
引导。回归测试断言 `DPMITEST.COM` 会走完整条路：

```
DPMI-HOST-OK       INT 2Fh AX=1687h 找到 DPMI 宿主
PM16-OK            宿主入口把我们切到 16 位保护模式
PM32-DOS-OK        远跳转到平坦 32 位选择子，从 32 位代码调用 INT 21h AH=9
REFLECTED-21H-OK   经 INT 31h AX=0300h 反射到的真实实模式 INT 21h 打印
RMREFLECT-OK       反射返回保护模式
DOSMEM-OK          INT 31h AX=0501h 分配 DOS 内存成功
```

尚未实现的部分（ring 3、分页、完整 DPMI）与分阶段计划见
[`docs/protected-mode.md`](docs/protected-mode.md)。

## 构建与运行

### Linux / macOS / WSL：`make`

只要有一个能产出 PE 的 GCC（Linux/macOS 上的 mingw-w64），整个系统就能构建，
WSL 里同样适用：

```sh
sudo apt install build-essential gcc-mingw-w64-x86-64 gcc-mingw-w64-i686 python3 make

make            # build/BOOTX64.EFI
make all        # 再加上 build/BOOTIA32.EFI
make image      # 再加上 build/UEFIDOS.img（可启动，AUTOEXEC 末尾停在 C:\> 提示符）
make sdk        # 再加上 build/HELLO64.EXE、build/HELLO32.EXE（原生 32/64 位程序）
make run        # 用 QEMU 启动镜像（设 OVMF_DIR=/usr/share/OVMF）
make clean
```

`make` 不需要 Visual Studio、不需要 PowerShell、也不需要任何 Python 包 —— 只要交叉
编译器、`make` 与 `python3`（标准库）。`make host` / `make test`（宿主测试器与指令级
测试向量）只在 Windows 上可用，因为宿主平台层直接调用 Win32 控制台与文件 API。

### 或者完全在 Docker 里构建

```sh
docker build -t uefi-dos .
docker run --rm -v "$PWD/out:/src/build" uefi-dos        # BOOTX64/IA32 + 镜像 + SDK
docker run --rm -v "$PWD/out:/src/build" uefi-dos make sdk
```

镜像里安装 `gcc-mingw-w64`，全部从源码构建，构建过程本身不下载任何二进制。

### Windows：PowerShell

依赖：

- Windows + MSYS2 `mingw64` gcc —— 一个 x86_64 工具链同时产出 64 位与 32 位 UEFI 程序
  （项目不用 libc，64 位除法助手在 `src/common/divdi3.c`）
- Python 3（镜像生成与手汇编测试程序，仅用标准库）
- QEMU 与 OVMF/edk2 固件（用于启动测试）

依赖：

- Windows + MSYS2 `mingw64` gcc —— 一个 x86_64 工具链同时产出 64 位与 32 位 UEFI 程序
  （项目不用 libc，64 位除法助手在 `src/common/divdi3.c`）
- Python 3（镜像生成与手汇编测试程序，仅用标准库）
- QEMU 与 OVMF/edk2 固件（用于启动测试）

```powershell
# 构建 BOOTX64.EFI、BOOTIA32.EFI、hosttest.exe 与 build/UEFIDOS.img
powershell -ExecutionPolicy Bypass -File build.ps1

# 在 QEMU + OVMF x86_64 上启动（串口日志写到 build\serial.log）
powershell -ExecutionPolicy Bypass -File run_uefi.ps1

# 用 32 位 OVMF 固件启动同一镜像
powershell -ExecutionPolicy Bypass -File run_uefi.ps1 -Firmware ia32

# 全量回归（宿主测试 + 两种固件启动）
powershell -ExecutionPolicy Bypass -File run_tests.ps1
```

路径等差异用环境变量覆盖，不必改脚本：

| 变量 | 含义 | 默认值 |
| --- | --- | --- |
| `UEFIDOS_GCC_DIR` | 存放 `gcc.exe` / `objdump.exe` 的目录 | `C:\msys64\mingw64\bin`，否则用 `PATH` |
| `UEFIDOS_PYTHON` | Python 解释器 | `python` |
| `UEFIDOS_QEMU` | `qemu-system-x86_64.exe` | `C:\Program Files\qemu\qemu-system-x86_64.exe` |
| `UEFIDOS_OVMF_DIR` | 固件目录（`edk2-*-code.fd`、`edk2-i386-vars.fd`） | `C:\Program Files\qemu\share` |
| `UEFIDOS_DOS211` | 你自己的 MS-DOS 2.11 软盘镜像 | 未设置 → 跳过软盘相关检查 |
| `UEFIDOS_DOS5` | 你自己的 MS-DOS 5 软盘镜像 | 未设置 → 跳过该项检查 |

## 交互式 QEMU 启动器

双击 `start_qemu.bat`（或运行 `run_interactive.ps1`）即可在 QEMU 窗口里启动
UEFI-DOS：按需构建、跑一段演示 `AUTOEXEC.BAT`（VER/DIR/HELLO/TELETYPE/MZEXE/
RUNNER/VRAM/APITEST/UPCALL），然后**停在 `C:\>` 提示符**让你自己输入命令：

```
start_qemu.bat                 # 窗口模式，启动到 C:\>
start_qemu.bat -Headless       # 无窗口，只留串口日志
start_qemu.bat -Firmware ia32  # 32 位载荷
```

在提示符下，`APITEST` 演示原生 32/64 位 API，`UPCALL` 演示 16 位程序调用原生服务，
`HELP` 列出内建命令，`SHUTDOWN` 关机。

若设置了 `UEFIDOS_DOS211`，演示镜像还会带上 `DOS211.IMG` 并挂成 `A:`。截图工具（仅用
标准库）：先用 `-monitor tcp:127.0.0.1:55555,server,nowait` 启动 QEMU，然后
`python tools/screenshot.py 55555 build/screen.ppm` 与
`python tools/ppm2png.py build/screen.ppm build/screen.png`。

## 原生 32/64 位程序（SDK）

DOS 程序是 16 位的；UEFI-DOS 另外还能跑**原生**程序：自由式（freestanding）PE 镜像
被映射到可执行内存、做完基址重定位后**直接在真 CPU 上调用** —— 没有解释器、没有模式
切换 —— 而它用的 DOS 服务、文件句柄、当前目录，和 16 位世界是同一套。

```sh
make sdk                       # 产出 build/HELLO64.EXE（PE32+）与 HELLO32.EXE（PE32）
```

```powershell
powershell -ExecutionPolicy Bypass -File sdk\build_sdk.ps1
```

一个原生程序就是一个普通 C 文件加一个入口函数：

```c
#include "uefidos/dosapi.h"
#include "uefidos/runtime.h"

int uefidos_main(const uefidos_exports *api, const char *args)
{
    uefidos_init(api);
    rt_puts("hello from a 64-bit program\n");

    u16 h;
    if (api->svc->open("HELLO.TXT", DOS_OPEN_READ, &h) == 0) {
        char buf[80]; u32 got;
        api->svc->read(h, buf, sizeof(buf) - 1, &got);
        api->svc->write(1, buf, got, &got);       /* 句柄 1 = 控制台 */
        api->svc->close(h);
    }
    i16 code;                                      /* 16 位下行调用 */
    api->svc->exec16("HELLO.COM", "", &code);
    return 0;
}
```

```
C:\> RUN64 HELLO64.EXE
RUN64: loading HELLO64.EXE as a native 64-bit image
=== UEFI-DOS native SDK demo ===
pointer size : 64 bit
DOS version  : 4.00
reading      : HELLO.TXT (16 bytes)
Hello UEFI-DOS!
wrote        : NATIVE.TXT (44 bytes)
Hello from 8086 code!
exec16       : HELLO.COM -> exit 0 (16-bit program ran)
NATIVE-OK
RUN64: exit code 0 -> NATIVE-OK
```

其中 `Hello from 8086 code!` 那一行，是 64 位程序启动的 16 位 `.COM` 打印出来的 ——
下行调用链完整跑通。位宽由加载器强制校验（64 位内核拒绝 32 位镜像：那段代码不可能在
64 位地址空间里执行）。完整的服务表、链接参数与已知限制见
[`docs/sdk-guide.md`](docs/sdk-guide.md)。

## 指令级解释器测试

`src/emu/emu.c` 是一个巨大的 `switch`，过去这里的回归往往表现为"某个游戏画面糊了"。
`src/emu/itest.c` 把每条指令变成"一段字节流 + 寄存器/内存期望值"，交给**真实解码器**
执行：

```powershell
build\hosttest.exe --itest          # 49 条用例
build\hosttest.exe --itest shift    # 只跑名字里带 shift 的用例
```

```
  [PASS] add ax,bx (reg dst)
  [PASS] shl ax,1
  [PASS] rep stosw (3 words, 2 store units)
  [PASS] jmp far (EA)
itest: 49 passed, 0 failed
ITEST PASSED
```

加一条用例就是改五行表格；格式、坑（宏里的逗号、`lodsb` 不动 `AH`）以及尚未覆盖的
部分见 [`docs/itest.md`](docs/itest.md)。

## 真机：U 盘 + autobanch

**U 盘。** 什么都不用装：一个 FAT32 卷里放上 `EFI\BOOT\BOOTX64.EFI`（32 位固件用
`BOOTIA32.EFI`）就是整个操作系统，同一卷上的其它文件就是 `C:`。Windows 1.01 可以
直接住在旁边 —— U 盘版就是这样：`WINDOWS\` 放 1.01 的整套文件，`AUTOEXEC.BAT` 写入
1.01/1.04 都需要的三条 `SETVER ... 3.30`（它们看到 UEFI-DOS 报的 DOS 4.00 会拒绝启动），
`CONFIG.SYS` 放 `FILES=40 / LASTDRIVE=D / EXECHIGH=ON / MOUSESPEED=2`，再用
`WIN1.BAT` / `BENCH.BAT` 做成一个词就能打的命令（`WIN1`、`BENCH`）—— 因为 shell 现在
能在提示符下直接执行 `名字.BAT`。真固件路径上的验证方式：把镜像当作**真正的 USB 设备**
挂到 QEMU + OVMF（`-device qemu-xhci` + `usb-storage`，不接其它磁盘，于是固件唯一的启动项
就是这根 U 盘），再用一条 QMP 事件移动虚拟 USB 鼠标：指针跟着走进 1.01 桌面
（`docs/windows1x.md` 第 38 轮）。

**autobanch。** `AUTOBANC.COM`（5,324 字节，源码 `tools/autobanch.asm`）是个纯 8086 的
.COM，用来测它所在的机器：ALU 链、`mul`、`div`、`rep movsw`/`stosw`/`lodsw` 的块速度、
`INT 21h` 调用开销、磁盘读吞吐，每项都测满一秒，外加 DOS 版本、显示模式、常规内存，
以及拿定时器芯片反推的 BIOS tick 频率。从 1.6.0 起模拟器会应答 8253 通道 0 的读操作
（`out 43h,0` 锁存，再 `in 40h` 两次取低/高字节），客人程序终于有一块真正的 1.193182 MHz
时钟；在这之前只能拿 55 ms 的 BIOS tick 计时，而它的频率被墙钟调速环不停重估，同一份程序
两次跑出 `MUL 2,080,000 /s` 和 `MUL 90,240 /s`。同一份程序、两台“机器”：Windows 宿主测试器上
`ALU 14.9M /s`、`拷贝 120 MB/s`、`INT 21h 486k /s`、`磁盘 145 MB/s`；在 QEMU + OVMF 里
（套了两层模拟）是 `1.6M /s`、`5.7 MB/s`、`221k /s`、`4 MB/s`。

## 图形、额外盘符与长文件名

**图形。** `GFXTEST.COM` 用 `INT 10h` 切到 mode 13h，通过 `AX=1012h` 装载整张
DAC 调色板，画出 320×200 并打印 `GFX-OK 320x200x256`；`VESATEST.COM` 走完 VESA
调用（`4F00`、`4F01`、带线性帧缓冲位的 `4F02`）进入 640×480×256，然后分五个
64KB 窗口把整屏画满。在 UEFI 下，模拟帧缓冲会转成 GOP 像素格式直接写进
`Mode->FrameBufferBase`：横向是整数倍重复每个源列，纵向是每个源行覆盖
`out_h / h` 个目标行，画面按 4:3 取尺寸而不是按帧缓冲自身的长宽比。真实显卡就是这个
行为——200 行的模式像素是约 1:2.4 的长条，不是方的——所以 320×200 的游戏依旧铺满宽度
（放大 2 倍），而 CGA 640×200 的 Windows 1.01 桌面会在 1280×800 屏上铺满整屏，而不是
缩在中间留黑边、字被压扁。图形模式下文本输出改走串口，否则控制台会把自己的文本网格重新画到画面
上。两条被放弃的固件 `Blt` 路径与细节见 [`docs/graphics.md`](docs/graphics.md)。

**每个卷都是一个盘符。** `plat_enum_blockdevs()` 向固件枚举所有 `BlockIo` 句柄：
启动卷排第一（`C:`），若存在逻辑分区就跳过整盘句柄（`D:` 不会与 `C:` 指向同一片
扇区），再按设备路径标注 `USB`/`SATA`/`NVME`/`SD`，依次挂成 `D:`、`E:`……只读介质
自动只读挂载。`DRIVES` 打印这张表：

```
C: >FAT32 UEFIDOS
D:  FAT32 USBSTICK
```

**长文件名。** LFN 链按 8.3 校验和验证，`open` 时大小写不敏感地解析，`DIR` 显示，
原生 API 一并返回。给一个 8.3 表达不了的名字（`Long Name Report.txt`）建文件时，
会写入 LFN 链并生成别名（`LONGNA~1.TXT`），原生 API 可用 `longname()` 把别名反查
回长名；DOS 程序依旧只见 8.3 —— 这正是设计：老的一侧保持老，新的一侧拿到真名。

```
C:\> RUN64 HELLO64.EXE
long name    : created "Long Name Report.txt"
long read    : this file has a VFAT long name
8.3 alias    : LONGNA~1.TXT -> Long Name Report.txt
...
C:\> DIR *.TXT
Long Name Report.txt         31 13:12  11-11-26
```

## 回归测试

`run_tests.ps1` 会先完整构建，再跑 34 项检查：FAT32 读/写自检；宿主命令解释器
DIR/TYPE/VER/COM/EXE/EXEC/显示 + 原生 API 与上行调用演示；宿主写路径；软盘镜像挂载
为 `A:`；在 2.11 镜像上写 FAT12；读取 2.11 与 MS-DOS 5 镜像；两项 QEMU/OVMF 启动
冒烟测试（x86_64 与 IA32）；阶段 4/6 语义与双路径对比；32 MB 与 1.9 GB FAT16 卷写入；
由真实 16 位代码调用 FCB 的 `FCBTEST.COM`；DOS 4.0 一致性探针 `DOS4TEST.COM`（DPB、
list of lists、扩展错误、`AH=6Ch` 的创建/打开/覆盖/拒绝四态、临时文件、truename、DBCS、
commit —— 共 30 项断言，最后打印一行 `DOS4-OK`）；以及 `KEYTEST.COM` —— 它通过 `INT 16h` 读五个键并打印扫描码，证明方向键和功能键确实以真实 BIOS 扫描码送达客户机。

需要 Microsoft DOS 软盘镜像的检查在 `UEFIDOS_DOS211` / `UEFIDOS_DOS5` 未设置时会
报告 `[SKIP]` 并跳过。

## 宿主测试器

`hosttest.exe` 在 Windows 上用文件模拟块设备，跑同一套 FAT 驱动、内核、命令解释器、
原生 API 与模拟器 —— 不经过 QEMU 的快速迭代：

```powershell
build\hosttest.exe build\UEFIDOS.img                 # FAT32 读/写自检
build\hosttest.exe --shell build\UEFIDOS.img "DIR" "TYPE HELLO.TXT" "APITEST" "UPCALL"
build\hosttest.exe --fatlist  "C:\path\to\floppy.img"  # 查看 FAT12/16/32 镜像
build\hosttest.exe --phase46  build\t_p46.img          # SHARE / FILES= / FCB / 锁 / 双路径
build\hosttest.exe --fat16    build\fat16_2g.img big   # 1.9 GB 卷 + 32 MB 文件
```

以下调试开关只影响宿主构建，用来让兼容性复现可重复：

| 变量 | 作用 |
| --- | --- |
| `UEFIDOS_MAX_STEPS=n` | 单个程序的指令预算（默认 200000000），每投递一个键就补满 |
| `UEFIDOS_HARD_STEPS=n` | 绝对预算，投递按键也不补，交互程序仍能被终止 |
| `UEFIDOS_KBD=k1,k2,…` | 脚本化按键：单字符，或 `ENTER ESC SPACE TAB BACKSPACE HOME END PGUP PGDN INS DEL UP DOWN LEFT RIGHT F1…F10`，以及 `CTRLA…CTRLZ` |
| `UEFIDOS_KBD_MAX_POLLS=n` | 轮询多少次后投递 `ESC`，让"等按键"循环结束（默认 100000） |
| `UEFIDOS_PSP_SEG=0x260` | 覆盖加载段，用于按固定 PSP 链接的程序 |
| `UEFIDOS_DUMP_VRAM=1` | 把模拟的 80×25 屏 dump 到 `build/vram_dump.txt`（带列标尺） |
| `UEFIDOS_DUMP_MEM=file` | 程序结束时把低端 640 KB 写文件（与真 DOS 下 QEMU `pmemsave` 的结果逐字节对比） |
| `UEFIDOS_DUMP_AT=CS:IP`（配合 `UEFIDOS_DUMP_AT_FILE=file`） | 执行第一次走到该地址时把低端 640 KB 存盘（默认 `build/mem_at.bin`）——用来在"分配器放弃"的那条指令上抓下程序的内存现场 |
| `UEFIDOS_TRACE_INTS=1`、`UEFIDOS_TRACE_VRAM=n`、`UEFIDOS_TRACE_STEPS=n`、`UEFIDOS_TRACE_WINDOW=CS:LO-HI`、`UEFIDOS_TRACE_PORTS=1` | 中断、显存写入、单步、地址窗口、端口 I/O 跟踪，输出在 `build/` |
| `UEFIDOS_TRACE_IRQ=1` | 硬件中断跟踪：每往客户机处理程序压入一个 INT 8h/9h 帧就打一行（`[irq] vec=08 depth=0 from CS:IP to CS:IP`），另加周期性 `[irqdbg]` 行（IF 状态、irq 嵌套深度、向量是否仍指向我们的桩） |
| `UEFIDOS_TRACE_SS=1` | 打印每一条改变了 `SS` 的指令，以及它落到的栈帧（`[ss] #1234 1409->0D00 sp=0826->0826 after 0D00:0592 next=0D00:0594 ax=...`）——程序悄悄跑到了错误的栈段（本应是自己的栈段却指向 PSP，或被错误的 `IRET` 恢复了过期栈帧）在 DOS 调用轨迹里完全看不出来；Windows 1.01 的 `FatalExit stack overflow` 就是这样被定位到「过期栈帧」而不是真正的栈溢出 |
| `UEFIDOS_TRACE_MOUSE=1` | 客户机每一次 `INT 33h` 在 `build/mouse_trace.txt` 打印一行（`INT33 AX=.. BX=.. at CS:IP`）——INT 21h 的 trace 看不到这个向量，所以"客户机从来没碰过鼠标"要有这一行才算证据（没选指点设备的 Windows 1.01 就是零调用） |
| `UEFIDOS_TRACE_PORT=1` | every access to the emulated Microsoft bus-mouse card (`[port] out 23F = 91 at CS:IP ax=...` in `build/port_trace.txt`) - shows whether the guest actually loaded an InPort driver, and which registers it uses |
| `UEFIDOS_MOUSE_WAIT=<ms>` | delay the first scripted mouse event (a 24 M-step run finishes in ~4 s, so a script that has to land after the desktop needs `UEFIDOS_MOUSE_WAIT=1000`) |
| `UEFIDOS_GFX_VERIFY=1` | 每次出帧后把整幅 CGA 位图重新展开一遍，与增量重画得到的画面逐像素比较（正常输出 `[gfx-verify] frames=450 ok (bad frames 0)`；不一致会打印第一个出问题的像素）——「只重画变化的部分」这条捷径的守门员，因为它的 bug 表现为残影而不是崩溃 |
| `UEFIDOS_MOUSE_SCALE=n` | host counts per count the emulated bus mouse reports (`n` or `nx,ny`; default 2 = about one CGA pixel per count) |
| `UEFIDOS_TICK_STEPS=<n>` | 强制固定每个 BIOS 定时器 tick 的模拟指令数。默认改为**跟随真实时间**：tick 速率持续校准到 18.2 Hz（与真实硬件一致），步数只决定中断落在哪条指令边界上；调小可给客人更多定时中断做压力测试 |
| `UEFIDOS_TRACE_FIND=1` | 客户机每一次 `INT 21h AH=4Eh/AH=4Fh` 打印一行，含从 DTA 里恢复的搜索状态与结果（`[find] 4F pat=??????????? attr=30 dir=2 idx=155 rc=1 name=`）——区分"程序在死循环是因为搜索永远不结束"和"因为搜索根本没开始"最快的手段 |
| `UEFIDOS_IRQ_OLDGUARD=1` | 恢复旧规则「任何 IRET 都结束硬件中断」，用于对比按帧判定的守卫（旧规则会让计时中断嵌套在「链到旧向量」的客户处理程序内部） |
| `UEFIDOS_TRACE_IVT=1` | 打印客户机每一次 `INT 21h AH=25h`（`[ivt] set 08 = 15B7:0244 by CS:IP`）——看程序装了哪个中断处理程序、以及到底有没有装，这是最快的手段 |
| `UEFIDOS_TRACE_PSP=1`、`UEFIDOS_TRACE_EXEC=1` | 打印每个新 PSP 的命令行尾部（及其后 16 字节）、每次 `INT 21h AH=4Bh`（路径、环境段、命令行远指针、调用者 PSP/DS），以及失败的 `AH=48h` 请求 |
| `UEFIDOS_TRACE_MEM=1` | 在 `INT 21h AH=4Ah` 之后、以及每次 `AH=48h` 失败时打印 DOS 内存 arena（MCB 链：段址、`M`/`Z`、owner PSP、大小、数据范围）——查看程序“先缩小再探测”的内存测算是否算对，这是最快的手段 |
| `UEFIDOS_EXEC_HIGH_IMAGE=1` | 实验开关（非默认）：把 EXE 镜像装到程序内存块的顶部、PSP 留在底部——这正是参考机 MS-DOS 5.00 跑 Windows 1.01 内核时的布局（默认关闭，因为程序普遍把 `PSP+0x10` 当作自己的段） |
| `UEFIDOS_TRACE_DIV=1` | `DIV`/`IDIV` 因商溢出陷入时打印 `CS:IP` 和各寄存器 |
| `UEFIDOS_TRACE_TERM=1` | 仅主机：每次 `INT 21h AH=4Ch` 打印调用它的 PSP、终止地址（`PSP:000Ah`）与父 PSP——用来区分“某个任务结束”和“整个会话结束” |
| `UEFIDOS_TRACE_PSP55=1` | 仅主机：每次 `INT 21h AH=55h`（创建子 PSP）打印当前 PSP、`DX`（新 PSP 段）与 `SI`（块大小，段落） |
| `UEFIDOS_DUMP_HALT=1` | 仅主机：程序停机时把前 1 MB 客户机内存写到 `build/mem_halt.bin`，便于事后读取任务表与内核单元 |
| `UEFIDOS_EXEC_HIGH=1` | 把 `EXEC` 的子进程贴着常规内存顶端装载（而不是紧跟调用者之后），用于试探对装载地址敏感的程序 |

程序撞到指令上限时，最后 64 步会 dump 到 `build/limit_dump.txt`。

## 性能基准：原生 64 位 API vs 原生 32 位 API vs 16 位 DOS 虚拟机

`bench/` 用同一批八种负载（整数运算、填充、拷贝、求和、DOS API 调用、字符输出、
文件读写、目录检索）在三个执行世界里跑完全相同的字节数与校验和，
方法和注意事项见 [`docs/benchmark.md`](docs/benchmark.md)。同机三次取中位数：

| 负载 | 16 位 DOS 虚拟机 | 原生 64 位 | 倍数 |
| --- | ---: | ---: | ---: |
| `alu`（16 位 LCG） | 1,424.8 纳秒/步 | 4.0 纳秒/步 | **358×** |
| `fill`（6 MB `STOSB`） | 7.6 MB/s | 5,153 MB/s | **675×** |
| `copy`（2.3 MB 拷贝） | 3.9 MB/s | 4,653 MB/s | **1,192×** |
| `scan`（3 MB 求和） | 3.4 MB/s | 3,743 MB/s | **1,111×** |
| `api`（`INT 21h` vs SDK） | 2,095 纳秒/次 | 1.1 纳秒/次 | **1,837×** |
| `text`（314 万字符） | 209.5 纳秒/字符 | 21.2 纳秒/字符 | **9.9×** |
| `file`（132 KB 写+读） | 不足一个 55 ms 时钟滴答 | 110 MB/s | — |
| `find`（1200 个目录项） | 不足一个 55 ms 时钟滴答 | 4,803 纳秒/项 | — |

在 QEMU + OVMF + WHPX 下（IA32 镜像，PE32 与 DOS 虚拟机同机）：`alu` 178×、
`fill` 745×、`copy` 581×、`scan` 1,066×、`api` 199×，而 **`text` 1.0×、
`file` 1.2×、`find` 1.0×** —— 字符输出、磁盘读写和目录检索两边一样慢，
因为时间花在平台上（串口镜像、EFI 块设备读写），不是花在客户机上。
一句话：吃 CPU 的 DOS 程序为解释器付 200–1200 倍代价，吃 I/O 的程序几乎不用付。

## 与真实 DOS 软件的兼容性

本仓库**不包含**任何 DOS 系统文件、商业应用或游戏 —— 测试镜像里只有
`tools/*.py` 生成的程序。要验证真实软件兼容性，请自备磁盘镜像
（`UEFIDOS_DOS211`、`UEFIDOS_DOS5`）或把程序拷进 FAT32 镜像。

`docs/compat.md` 记录了一次 CardPuter86 时期 DOS 程序（游戏、终端、汇编器、硬件
自检）的兼容性扫描（镜像由作者自备），包括这次扫描暴露的五个模拟器缺陷：ALU 方向位、
移/循环选择子编号、`0040:001A/001C/001E` 处缺失的 BIOS 键盘缓冲区、中断向量不可调用、
以及缺失的 `INT 1Ah` 计时。这些程序是第三方作品，不属于本仓库。

另外注意：`INT 21h AH=30h` 现在报告 DOS **4.00**（`AX=0x0004`），让现代工具走它们
的 DOS 4+ 分支。0.8.0 及之前报告的是 `2.10`（`AX=0x0A02`），因为 Compaq DOS 2.11 的
`SYS.COM` 版本门槛会拒绝大于 10 的次版本号 —— 报 4.00 的代价正是这一点：那张 2.11
软盘上的 `SYS.COM` 现在会拒绝运行。想回到旧行为，`src/uefidos_config.h` 里注释写明了
两行改法（`UEFIDOS_DOSVER_MAJOR 2`、`..._MINOR 11`、`..._COMPAT_MINOR 10`）。

### Windows 1.x / 2.x

在 CGA 图形模式下，文本服务现在会把 8x8 字形直接画进交错位图（`src/common/font8x8.c`，公有领域字体；模式 4/5 是 40 列、模式 6 是 80 列），所以程序切到 CGA 模式后再用 `AH=0Eh` 打印的内容是看得见的——Windows 1.01 的启动横幅就是这么打印的。`tools/make_cgatext.py` 生成的 `CGATEXT.COM` 就是回归项 `graphics: INT 10h text services paint glyphs in CGA mode 4` 的探针。

`INT 10h` 的 CGA 模式、`INT 33h` 鼠标驱动、硬件中断注入都是为 Windows 加的。
**Windows 1.01** 的 `SETUP` 在合并安装卷上能完整装完（识别 CGA、拷完 build/utility
盘、生成 `WIN.COM`/`WIN100.BIN`/`WIN100.OVL`）；`WIN` 在内核版本门槛被
`SETVER WIN.COM 3.30` / `SETVER WIN100.BIN 3.30` 满足后启动内核，**内核现在会把它的
启动画面画出来**：切到 CGA 640×200、画出 “MICROSOFT” logo，然后才以退出码 1 结束。
在它之前挡着的是两个 EXEC 的真 bug，都已修掉：

* `INT 21h AH=4Bh` 原来只拷“计数 + 字符串”，遇到第一个 CR 就截断。DOS 会把调用方
  **整个 128 字节命令行缓冲区**（`PSP:0080h..00FFh`）原样复制给子进程，而 3.0 之前的
  软件就往那里藏数据：`WIN.COM` 把字 `'XW'` 写在 `PSP:00FEh`，Windows 内核
  （`CS:653Eh`）没有这个标记就拒绝启动。
* 命令行**计数字节不含结尾的 CR**，所以光命令的 count 是 0（CR 仍在 `0081h`），不是 1。
  `WIN.COM` 用 `0081h+count` 定位它要追加的覆盖文件名、且从不回写 count；差一个字节就
  把路径推后两字节，内核于是拼出一个 30 字符的模块名，而不是 13 字符的 `C:WIN100.BIN`。

第三个决定性的调用是 `INT 21h AH=47h`（取当前目录）：我们在路径前多加了一个反斜杠，
且根目录返回 `AX=0000`，而真 MS-DOS 5 返回的是不带前导反斜杠的路径与 `AX=0100h`。
Windows 把这个答案拼进 overlay 名字，于是名字多了分隔符、长了 8 字节，模块数据库的
请求也跟着变大。修好格式、并把同一批文件平铺到根目录（真 DOS 参考跑就是这么摆的）后，
内核跑到 129 次 DOS 调用并把启动 logo 画了出来。`INT 21h AH=57h`（取文件日期时间）之前也是
个返回 0 的空壳；现在句柄携带目录项时间戳，SFT 也一并发布。剩下的分歧是：
内核打开 `WIN100.OVL`、取了时间戳、然后不读就关掉并仍以 1 退出，因为它自己的局部堆
（`ne_heap` = 512 字节 → 可用 428）比该布局下模块表要的 435 字节少了几个字节。追踪与
arena/堆转储对照都在
[`docs/windows1x.md`](docs/windows1x.md)。`TAILCHK.COM` 回归（`COUNT=00 C81=0D`）
防止 tail 语义再漂回去。

**Windows 1.0 Developer Release 5（1984-11-04）** 可以用 `tools/install_win1x.py`
按它 `INSTALL.BAT` 的布局装进 UEFI-DOS 镜像（`start_win1x.bat` 双击启动），但它的
`KERNEL.EXE` 在自己引导阶段就把自己的代码和栈清零了 —— 在发出第一个 `INT 21h` 之前
就死了。同一批文件放到**真实 Compaq MS-DOS 2.11** 启动软盘上跑，表现完全一样（黑屏
挂死，COM1 也没有输出），所以这不是 UEFI-DOS 的问题：这个 DR5 内核在任何标准 DOS
EXE 装载下都会写坏自己。证据与反汇编见 `docs/windows1x.md`。

Windows/286 2.10 需要 286 保护模式和 EMM，UEFI-DOS 目前没有。

**Windows 1.0 Developer Release 5（1984-11-04）** 可以用 `tools/install_win1x.py`
按它 `INSTALL.BAT` 的布局装进 UEFI-DOS 镜像（`start_win1x.bat` 双击启动），但它的
`KERNEL.EXE` 在自己引导阶段就把自己的代码和栈清零了 —— 在发出第一个 `INT 21h` 之前
就死了。同一批文件放到**真实 Compaq MS-DOS 2.11** 启动软盘上跑，表现完全一样（黑屏
挂死，COM1 也没有输出），所以这不是 UEFI-DOS 的问题：这个 DR5 内核在任何标准 DOS
EXE 装载下都会写坏自己。证据与反汇编见 `docs/windows1x.md`。

Windows/286 2.10 需要 286 保护模式和 EMM，UEFI-DOS 目前没有。

## 从图形模式交还文本模式

退出图形模式不只是“别再写像素”：缩放后的游戏画面只占屏幕中间一块（四周是边距带），
而固件控制台只重画它自己的字符网格。于是 Windows 1.x 的启动画面会**残留**在屏幕
上——`C:\WINDOWS>` 提示符回来时，底下还压着被弃置 logo 的两块白斑。现在
`plat_video_text()` 会把整块线性帧缓冲擦掉（`gfx_clear()`）并刷空 25x80 的字符网格，
`plat_video_gfx_begin()` 进图形模式时也擦一次，边距带因此是黑的而不是上一屏的文字。

## 目录结构

```
src/
  uefi/main.c        入口、启动横幅、挂载 C:、发布 API 表、跑命令解释器
  uefi/efi_plat.c    UEFI 平台层：ConOut/ConIn、BlockIo（全部卷）、GOP 帧缓冲、
                     RTC、计时、串口诊断、关机
  plat.h             平台抽象（Windows 宿主也有实现）
  common/util.c      自立 mem/str 例程（不用 libc）
  common/divdi3.c    64 位除法助手（-m32 -nostdlib 需要）
  common/cp437.c     CP437 → Unicode 表，供控制台镜像使用
common/font8x8.c   公有领域 8x8 字体（CGA 图形模式下的文本输出）
  fs/fat.c|h         块设备上的 FAT12/16/32 驱动（三者都有写路径）
                     含 VFAT 长文件名的解析与写入
  kernel/dos.c|h     驱动器（多卷）、含长文件名的路径解析、文件句柄、find/DTA、
                     CONFIG.SYS、SHARE 模式、字节区间锁、只读删除保护
  api/dosapi.c|h     原生 32/64 位 DOS API（与 INT 21h 对齐的服务表 + 导出）
  api/native.c|h     原生 PE 加载器：映射、重定位，在真 CPU 上调用 uefidos_main()
  shell/shell.c|h    类 COMMAND.COM 解释器与批处理执行
  emu/emu.c          8086 实模式解释器、PSP/IVT、.COM/.EXE 加载器、
                     文本显存镜像 + 图形模式与 VGA DAC
  emu/int21.c        INT 21h / INT 10h / INT 13h / INT 16h / INT 1Ah 服务
  emu/fcb.c          DOS 4.0 FCB 调用族（AH=0Fh..28h）
  emu/int2f.c        INT 2Fh 原生命令复用（16 位 → 原生上行调用）
  emu/dpmi.c         DPMI 0.9 宿主：INT 2Fh/1687h、INT 31h、INT 60h 入口
  emu/int33.c        INT 33h 鼠标驱动（位置、按键、事件回调）
  emu/itest.c        指令级测试向量（hosttest --itest）
  host/              Windows 平台 + 自检/命令解释器/fatlist/phase46/fat16 测试器
sdk/
  include/uefidos/   dosapi.h（公开 ABI）、runtime.h（自立辅助函数）
  examples/hello64.c 原生演示程序（文件 I/O、查找、时钟、exec16）
  Makefile           用 mingw 交叉编译器构建 HELLO64.EXE / HELLO32.EXE
  build_sdk.ps1      Windows 上的同一套构建
tools/
  fat32.py           FAT32 格式化器（无依赖）
  make_gfx_test.py   生成 GFXTEST.COM / VESATEST.COM（图形探针）
  gfx_shot.ps1       在 QEMU 里启动镜像并给帧缓冲截图
  make_image.py      镜像生成器（启动文件、文本文件、AUTOEXEC.BAT）
  make_hello.py      生成 HELLO.COM / TELETYPE.COM / MZEXE.EXE / RUNNER.COM /
                     VRAM.COM / UPCALL.COM
  make_pm_tests.py   手汇编 DPMITEST.COM（实模式 → PM16 → PM32 → 反射）
  make_fcb_test.py   手汇编 FCBTEST.COM（FCB 建/写/读/删）
  make_dos4_test.py  手汇编 DOS4TEST.COM（DOS 4.0 调用面，30 项检查）
  make_tools.py      生成内置工具 INFO/CAL/SUM/HEX/CLOCK
  make_release.ps1   打包"开箱即用"发布版（镜像 + start.bat）
  mkfat16.py         稀疏 FAT16 格式化器（32 MB .. 1.9 GB 测试卷）
  fat_extract.py     只读 FAT12/16/32 提取器（list/get/extract）
  extract_dos_file.py  按簇链从裸 FAT 镜像里取出单个文件
  qemu_probe.py      通过 QEMU monitor 驱动 UEFI shell
  qmon.py qtype.py screenshot.py ppm2png.py   QEMU monitor/键盘/截图助手
docs/                兼容性报告、DOS 4.0 语义、迁移坑、保护模式/DPMI 笔记
Makefile Dockerfile   一条命令构建（Linux/macOS/WSL，以及容器内）
build.ps1 run_uefi.ps1 run_interactive.ps1 run_tests.ps1 start_qemu.bat
```

## 设计要点

- **没有 BIOS，没有 V86，不用硬件虚拟化。** 16 位 DOS 软件由软件 8086 CPU 在模拟内存
  上解释执行，因此可移植到 x86_64 与 IA32 两种 UEFI（以及任何宿主），不依赖 VT-x/AMD-V。
- **中断重定向。** 受服务的中断指向每向量一条跳板 `F000:E000+n*4`（`INT n; IRET`），
  模拟器认出这是自己的入口，于是 `pushf; call far [vector]` 与 `int n` 两种调用约定都
  像真 BIOS，程序自己装的中断处理程序（`INT 21h AH=25h`）也照常工作。
- **显示。** 模拟的 80×25 文本屏就在 `B800:0000`，写入会标脏，然后在中点边界与长时间
  运行期间被拷到 UEFI 控制台。
- **EXEC（AH=4Bh）。** 子程序加载到全新段、带自己的 PSP，在同一颗模拟 CPU 上运行；
  子进程结束时父进程的寄存器、DTA 与句柄表被恢复。
- **段缓存与 `op32`。** 32 位代码段的默认操作数/地址宽度是 32，`0x66`/`0x67` 反而切回
  16 位 —— 所有宽度判断都走 `op_is32()` / `ad_is32()`，而不是裸前缀标志。
- **FAT 写路径**由 FAT12/16/32 共用；挂载的软盘镜像拥有一层块设备垫片，写入被转发到
  `C:` 上映像文件的簇链；FAT 扇区缓存有 8 个槽位，避免簇链遍历反复读盘（QEMU 里写
  8 个扇区从 32.7 秒降到 113 毫秒）。
- **路径模型**：目前只支持 8.3 名；`\`、`/`、`.`、`..` 归一化，盘符 `A:`..`D:`，先探测
  MBR 分区，失败再按超级软盘处理。

## 值得一提的已修 bug

1.1.0 之后的 Windows 1.01 攻关又逮到四个：

- **`AH=36h` 在每块盘上都报“0 字节可用”。** 它把 FAT 链值为 `0FFFFFFFDh` 的簇
  当成空闲（真正的空闲簇链值是 0），只扫 3 万个簇，还把每扇区字节数写死成 512，
  于是 `BX` 永远是 0。安装程序每次写文件前都会查这个数——Windows 1.01 的
  `SETUP` 就是其中之一——读到 0 就当“磁盘满”。现在直接返回卷维护的空闲簇数。
- **`AH=25h` 用错了寄存器取中断号。** 设置中断向量的调用把中断号放在 **`AL`**，
  实现却按 `AH` 算 IVT 槽位，于是不管调用者要哪个向量，写进去的都是 37 号槽。
  只保存/恢复向量的程序察觉不到；真正*安装*处理程序的程序会当场失败——Windows
  1.x 用 `INT 22h` 这么做，随后回读向量，读不到就打 `Incorrect DOS version` 退出，
  这正是 1.01 卡了很久的地方。
- **`AH=50h`（设置当前 PSP）是个空操作。** 它落到“未知调用，直接报成功”的 default
  分支，`g_dos.psp_seg` 一直是 0，所有记录当前 PSP 的内部结构与程序看到的都不一致。
- **把 DOS 内部结构用 `emu_wb` 写，在 DPMI 下会炸。** 新加的 SFT/SDA/JFT 一开始
  走 `emu_wb(e, MAGIC_SEG, …)`，保护模式下 `0F000h` 会被当选择子解析并触发保护
  错误，`DPMITEST` 的 32 位那一半就此挂掉；现在全部改成按线性地址写，回归里也加了
  `AH=25h/34h/50h/51h/52h/5D06h` 与 `PSP:18h` 作业文件表的用例。

1.0.0 这一批来自实跑 DOOM 0.99（见 `docs/doom.md`）——它自带的 DOS/16M 加载器
是最苛刻的 CPU/DOS 一致性测试：

- **`D6h`（SALC）曾是未知指令。** Windows 1.01 从 `WIN100.OVL` 载入的第一个模块会执行
  未公开的 8086 指令 `D6h`，模拟器当时直接报 `UEFI-DOS: unsupported 8086 opcode 0xD6`
  并终止。现已实现为 `AL = CF ? 0FFh : 0`（不影响标志位），并补了两条指令测试向量。
- **`POPF` 丢弃了 IOPL 与 NT**（掩码 `0x0FD5`，那是 8086/286 的行为）。扩展器写
  `FLAGS=0F000h` 再读回来判断是 386 还是 286，于是在一个**已经支持保护模式**的
  模拟器上打出 `DOS/16M error: [15] protected mode available only with 386 or 486`。
  386/486 的 12-14 位可写、只有第 15 位保留，16 位 `POPF` 现在按 `0x7FD5` 掩码。
- **缺 `0F BA`**（立即数位的 `BT`/`BTS`/`BTR`/`BTC`）——加载器通过 CPU 检测后
  执行的下一条指令，模拟器直接报 `unsupported 386 opcode 0F BA` 停机。
- **环境块里没有程序路径**。DOS 把被执行的程序全路径放在 `env:2`（前面是串计数
  字），所有 DOS 扩展器都靠它重新打开自己的镜像。我们只写了 `PATH=C:\`，于是
  加载器打开 `""`，随后报 `not a DOS/16M executable 'DOOM.EXE'`。`build_psp()`
  现在写完整的 DOS 布局，包括 DOS 5 的 "extra strings" 尾块。

- `fat_read_chain_byte` 在跨多个 512 字节块读取时重复累加输出偏移、并且重加了扇区索引，
  导致多簇 `.COM`/`.EXE` 整体偏移一个簇加载。
- `INT 21h AH=35h` 会把内部的 `F000:FFF0` 服务标记泄漏给程序（应返回可远调用的 IRET 跳板）。
- ALU 方向位（`0x02/0x03/0x0A/0x0B/…/0x2B/0x3B`）：寄存器形式把结果写回了**源**操作数，
  于是 `sub bx,ax` 等于没改 `BX`。
- `do_shift` 里移/循环的选择子编号写成了 `0=SHL,1=SHR,2=SAR,3=ROL,4=ROR,…`，而架构编码是
  `0=ROL,1=ROR,2=RCL,3=RCR,4=SHL,5=SHR,6=SAL,7=SAR`，于是 `SHL AX,1` 实际跑成
  `ROR AX,1` —— 这正是当年所有游戏画面错位的根因。
- FCB 调用从 `ES:DI` 取 FCB、从 `DS:DX` 取 I/O 缓冲区，正确约定是 `DS:DX` 取 FCB、
  缓冲区取 DTA。
- `dos_fat_name()` 无条件解引用可能为 NULL 的 `ok` 指针；`dos_unlink()` 不拒绝只读文件。
- FAT 扇区缓存原本只有单个槽位，簇链遍历反复读盘 —— 写 8 个扇区要 32720 毫秒，改成 8 槽
  缓存后 113 毫秒。
- `INT 21h AH=3Ch` 对已存在的文件做截断时，把目录项的位置查回到了**刚被清零的同一个结构体**里，
  `fat_find()` 因此把旧的簇号与大小又写了回去：文件指向一个刚刚被释放的簇
  （`FAT[簇] == 0`），下一次写入直接报"损坏"（DOS 错误 0x1E）。修法是另用一份临时目录项查位置，
  并且**先**把目录项收缩、**再**释放簇链。这个 bug 是 SDK 示例连续两次创建同一个文件才暴露出来的。
- `src/efi/efi.h` 里 `AllocatePages`/`AllocatePool` 的内存类型参数写成了 `UINT64`/`UINT32`，
  而固件 ABI 里 `EFI_MEMORY_TYPE` 是 `UINTN`：IA32 上多压了 8 字节，于是**每一个**原生镜像
  加载都失败并打印 `native loader: out of memory`，而参数宽度恰好对上的 x86_64 却正常。
  改成 `UINTN` 并补了 `EfiLoaderCode` 池回退，现在两种固件各自的原生程序都能跑
  （IA32 冒烟测试已验证）。
- **新指令级测试框架第一次运行报了 4 条失败，逐条排查后全部是测试自己期望值写错**
  （`div` 把商写进 `AX`、`lodsb` 不改 `AH`、有一处 `mov [bx],ax` 夹具写的正是原值）。
  这正是想要的结果：先把标尺校准，再怀疑解释器。

- `INT 21h AH=19h`（取当前驱动器）永远返回 `A:`，`AH=0Eh` 根本没有真正切换驱动器，
  `AH=2Ah` 的星期值是写死的 1 而不是算出来的 —— 日历和星期相关逻辑因此全错。
  这三个问题都是写内置 `INFO`/`CAL` 工具时测出来的。

- **方向键以及所有扩展键被静默丢弃**：两个平台层的 `plat_kbd_poll()` 都把
  `EFI_INPUT_KEY.ScanCode` 原样返回（`UnicodeChar == 0` 时干脆返回“没有键”），
  host 层则把 `0x00`/`0xE0` 序列的第二个字节扔掉。于是所有读 BIOS 键盘缓冲区的菜单、
  编辑器和小游戏都收不到任何光标键。现在 EFI 扫描码会翻译成 PC 扫描码集 1，并以
  `0x100 | scan` 交给模拟器，在 BIOS 缓冲区里落成“扫描码 + ASCII 0”。连带修掉两个键盘问题：
  `INT 16h AH=01h` 会把本该只是“看一眼”的键消费掉（先查后读就丢键，菜单一次跳两格）；
  交互程序永远不会被终止，因为每投递一个键就把指令预算补满（宿主侧新增
  `UEFIDOS_HARD_STEPS` 作为不补的绝对上限）。
- **`INT 10h AH=09h/0Ah` 根本没有写显存** —— 它把字符塞进控制台流、再用空格和换行去
  “凑”位置；随后屏幕镜像又用空的显存把它重画掉，于是任何自己画屏的程序都是黑屏：
  内置的 2.11 编辑器 `TE.COM` 明明已经正确读到文件，看起来却是“打不开文档”。
  现在全部文本服务（`AH=00h 02h 03h 06h 07h 08h 09h 0Ah 0Eh 13h`）都作用于模拟显存 +
  BIOS 数据区光标（`0040:0050`），并实现了真正的窗口滚动。同时如果固件提供 80×25 模式，
  控制台会切过去，让客户机屏幕占满整屏而不是浮在一个独立控制台区上方；镜像刷新也只重画
  真正变化了的行。
- 指令 `0x62/0x63/0x69/0x6B/0x6C-0x6F`（BOUND、ARPL、IMUL 立即数形式、INSB/W、OUTSB/W）
  缺失，导致内置 `MINIGAME` 合集一启动就撞 `unsupported 8086 opcode 0x6F` 停住。

## 限制与路线

- **还没有 ring 3**：DPMI 客户仍运行在 ring 0。没有 TSS，没有 `CR3` 页表与 `#PF` 分发；
  `AX=0600h`（分页）与 `AX=0B00h`（硬件中断）是桩。
- 只支持 8.3 名（不能创建 LFN）；只有文本模式（未模拟 `INT 10h` 图形模式）。
- `REN` 只在同一目录内；`COPY` 不支持通配符；挂载的 `A:`/`B:` 镜像大小固定。
- FAT32 的 `FSInfo` 空闲簇数不写回（内核内存里维护 `free_count`）。
- 未实现 TSR 常驻（`INT 27h` 只终止程序）。
- 单文件按 DOS 4.0 语义限 32 MB（理由见 `docs/dos4-semantics.md` §4.6）。
- 目前只挂载启动卷（`C:`）：其他 UEFI 块设备（U 盘、其他分区）还没有枚举成
  `D:`/`E:` —— 设计见 [`docs/roadmap-video-usb-lfn.md`](docs/roadmap-video-usb-lfn.md)。
- 原生程序：64 位构建不能运行 32 位镜像（反之亦然）；除 C SDK 外还没有
  C++/Zig/Rust 的接入胶水代码。
- 路线（顺序按设计文档的建议）：把所有块设备枚举成 `D:`/`E:`（半天）→ LFN 读取
  （1 天）→ 经 GOP 实现 VESA 640×480×256（3 天）→ LFN 创建 → ring 3 + TSS/门 →
  `CR3` 分页 + `#PF` → DPMI 0600/0B00 → 扩充兼容性矩阵。

## 许可证

MIT —— 见 [`LICENSE`](LICENSE)。

本仓库**只**分发原创源码、由自带工具生成的测试程序与文档。Microsoft MS-DOS / PC-DOS
系统文件、商业 DOS 应用与游戏、OVMF/edk2 固件、QEMU 二进制都不在此分发；请自行获取，
并不要把它们提交进本仓库。