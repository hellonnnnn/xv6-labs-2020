// Physical memory layout

// qemu -machine virt is set up like this,
// based on qemu's hw/riscv/virt.c:
//
// 00001000 -- boot ROM, provided by qemu
// 02000000 -- CLINT
// 0C000000 -- PLIC
// 10000000 -- uart0 
// 10001000 -- virtio disk 
// 80000000 -- boot ROM jumps here in machine mode
//             -kernel loads the kernel here
// unused RAM after 80000000.

// the kernel uses physical memory thus:
// 80000000 -- entry.S, then kernel text and data
// end -- start of kernel page allocation area
// PHYSTOP -- end RAM used by the kernel
// EMU virt 虚拟机的物理内存布局（注释部分）
// QEMU virt 机型的物理地址分配是固定的（由 qemu 源码 hw/riscv/virt.c 定义），xv6 完全适配这一布局：
// 物理地址范围	  用途	      关键说明
// 0x00001000	Boot ROM	QEMU 提供的启动固件，负责加载内核
// 0x02000000	CLINT	    本地中断控制器（含定时器）
// 0x0C000000	PLIC	    可编程中断控制器（处理外设中断）
// 0x10000000	UART0	    串口外设（控制台输入输出）
// 0x10001000	VirtIO      磁盘	    虚拟磁盘接口
// 0x80000000	内核加载地址	Boot ROM 跳转到此处执行内核，-kernel 参数加载内核到该地址
// 0x80000000~PHYSTOP	可用 RAM	内核和用户进程的内存都从这部分分配

// qemu puts UART registers here in physical memory.
// 作用：内核通过读写 UART0 地址的寄存器，实现控制台输入输出（如 printf 底层）。
#define UART0 0x10000000L // UART0 寄存器基地址
#define UART0_IRQ 10 // UART0 中断号

// virtio mmio interface
// 作用：内核通过该地址访问虚拟磁盘，实现文件系统的底层读写。
#define VIRTIO0 0x10001000 // virtio0 磁盘寄存器基地址
#define VIRTIO0_IRQ 1 // virtio0 中断号

// local interrupt controller, which contains the timer.
// 核心作用：提供定时器中断（xv6 的进程调度依赖该定时器）；
// hartid：RISC-V 核的编号（xv6 默认支持多核），每个核有独立的 MTIMECMP，当 MTIME 达到 MTIMECMP 值时触发定时器中断。
#define CLINT 0x2000000L // CLINT 基地址
#define CLINT_MTIMECMP(hartid) (CLINT + 0x4000 + 8*(hartid)) // 每个核的定时器比较寄存器地址
#define CLINT_MTIME (CLINT + 0xBFF8) // cycles since boot. // 系统启动后的累计时钟周期

// qemu puts programmable interrupt controller here.
// PLIC 是全局中断控制器，处理所有外设中断（UART、VirtIO 等），以下宏定义了 PLIC 各寄存器的偏移：
#define PLIC 0x0c000000L // PLIC 基地址
#define PLIC_PRIORITY (PLIC + 0x0) // 中断优先级寄存器基地址
#define PLIC_PENDING (PLIC + 0x1000) // 中断挂起寄存器（哪些中断待处理）
// RISC-V 有多个特权级，xv6 运行在 S 态（Supervisor，监督态），M 态（Machine，机器态）是最底层特权级（bootloader / 固件用）：
// PLIC 为 M/S 态分别提供独立的寄存器，避免特权级干扰；
// xv6 只操作 S 态相关寄存器（PLIC_Sxxx），M 态寄存器（PLIC_Mxxx）仅固件 / 启动代码用。
#define PLIC_MENABLE(hart) (PLIC + 0x2000 + (hart)*0x100) // 第一组：中断使能寄存器（ENABLE）→ 控制 “哪些中断能发给核”
#define PLIC_SENABLE(hart) (PLIC + 0x2080 + (hart)*0x100)
#define PLIC_MPRIORITY(hart) (PLIC + 0x200000 + (hart)*0x2000) // 第二组：中断优先级寄存器（PRIORITY）→ 控制中断的优先级
#define PLIC_SPRIORITY(hart) (PLIC + 0x201000 + (hart)*0x2000)
#define PLIC_MCLAIM(hart) (PLIC + 0x200004 + (hart)*0x2000) // 第三组：中断请求寄存器（CLAIM/COMPLETE）→ 核通过该寄存器 “申请中断” 和 “完成中断处理”
#define PLIC_SCLAIM(hart) (PLIC + 0x201004 + (hart)*0x2000)

// the kernel expects there to be RAM
// for use by the kernel and user pages
// from physical address 0x80000000 to PHYSTOP.
#define KERNBASE 0x80000000L  // 内核物理/虚拟地址起始点
#define PHYSTOP (KERNBASE + 128*1024*1024) // 内核可用物理内存结束点（共128MB）

// map the trampoline page to the highest address,
// in both user and kernel space.
// TRAMPOLINE：蹦床页, 所有进程共享这一页物理内存(映射到 trampoline.S 的代码), 同时映射到「内核虚拟地址空间」和「用户虚拟地址空间」
#define TRAMPOLINE (MAXVA - PGSIZE) // 最高虚拟地址减一页（MAXVA=0x80000000000，Sv39上限）

// map kernel stacks beneath the trampoline,
// each surrounded by invalid guard pages.
// KSTACK：内核栈地址,每个核（p 是核编号）的内核栈位于 TRAMPOLINE 下方；每个内核栈占用 1 个 PGSIZE（4KB），且前后各有 1 个「无效保护页」（间隔 2*PGSIZE）；
// 保护页的作用：防止内核栈溢出时覆盖其他内存（溢出会触发页故障，避免系统崩溃）。
#define KSTACK(p) (TRAMPOLINE - ((p)+1)* 2*PGSIZE) 

// User memory layout.
// Address zero first:
//   text
//   original data and bss
//   fixed-size stack
//   expandable heap
//   ...
//   TRAPFRAME (p->trapframe, used by the trampoline)
//   TRAMPOLINE (the same page as in the kernel)
// TRAPFRAME：进程上下文帧
// 作用：每个进程的 trapframe 存储在该地址，包含用户态的寄存器上下文（PC、SP、通用寄存器等）
// 位置：在 TRAMPOLINE 下方一页，仅内核可访问，蹦床页代码通过该地址恢复 / 保存用户态上下文。
#define TRAPFRAME (TRAMPOLINE - PGSIZE)
