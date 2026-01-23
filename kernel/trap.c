#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"

// 保护 ticks 计数器的自旋锁（多核心安全）
struct spinlock tickslock;
// 系统启动后的时钟滴答数（计时器中断累加）
uint ticks;

// 外部声明：蹦床页的汇编函数（trampoline.S）
extern char trampoline[], uservec[], userret[];

// in kernelvec.S, calls kerneltrap().
// 外部声明：kernelvec.S 中的内核陷阱入口，会调用 kerneltrap()
void kernelvec();

// 外部声明：设备中断处理函数（识别并处理外设中断）
extern int devintr();

void
trapinit(void)
{
  initlock(&tickslock, "time");
}

// set up to take exceptions and traps while in the kernel.
// 设置内核态的陷阱入口为 kernelvec（汇编函数），内核执行时触发的所有陷阱（中断 / 异常）都会跳转到 kernelvec
void
trapinithart(void)
{
  w_stvec((uint64)kernelvec);
}

//
// handle an interrupt, exception, or system call from user space.
// called from trampoline.S
//
void
usertrap(void)
{
  int which_dev = 0;

  // 校验：必须来自用户态（SSTATUS_SPP=0 表示上一级是用户态）
  if((r_sstatus() & SSTATUS_SPP) != 0)
    panic("usertrap: not from user mode");

  // send interrupts and exceptions to kerneltrap(),
  // since we're now in the kernel.
  w_stvec((uint64)kernelvec);

  struct proc *p = myproc();
  
  // save user program counter.
  p->trapframe->epc = r_sepc(); // 保存陷阱发生时的用户PC
  
  // 场景1：处理系统调用（scause=8 表示用户态 ecall）
  if(r_scause() == 8){
    // system call
    // 若进程已被标记为 killed，直接退出
    if(p->killed)
      exit(-1);

    // sepc points to the ecall instruction,
    // but we want to return to the next instruction.
    // 调整 epc：sepc 指向 ecall 指令，返回时需执行下一条（+4 字节）
    p->trapframe->epc += 4;

    // an interrupt will change sstatus &c registers,
    // so don't enable until done with those registers.
    // 开启中断（此前陷阱触发时硬件自动关中断，系统调用可响应外设中断）
    intr_on();

    // 分发系统调用（syscall.c）：读取 trapframe 的 a7（调用号），执行对应函数
    syscall();
  } else if((which_dev = devintr()) != 0){ // 场景2：处理设备中断（devintr 识别中断类型，返回非0表示处理成功）
    // ok
  } else { // 场景3：未知异常（如页面错误、非法指令）
    // 打印错误信息，标记进程为 killed
    printf("usertrap(): unexpected scause %p pid=%d\n", r_scause(), p->pid);
    printf("            sepc=%p stval=%p\n", r_sepc(), r_stval());
    p->killed = 1;
  }

  // 若进程被标记为 killed，退出进程
  if(p->killed)
    exit(-1);

  // give up the CPU if this is a timer interrupt.
  // 若为计时器中断（which_dev=2），让出 CPU 调度其他进程
  if(which_dev == 2){
    if(p->alarm_number != 0 && ++p->alarm_count == p->alarm_number && p->is_alarming == 0) {
      // 保存寄存器内容
      memmove(p->alarm_trapframe, p->trapframe, sizeof(struct trapframe));
      // 更改陷阱帧中保留的程序计数器，注意一定要在保存寄存器内容后再设置epc
      p->trapframe->epc = p->alarm_handler;
      p->alarm_count = 0;
      p->is_alarming = 1;
    }
    yield();
  }
  // 返回到用户态
  usertrapret();
}

//
void
usertrapret(void)
{
  struct proc *p = myproc();

  // we're about to switch the destination of traps from
  // kerneltrap() to usertrap(), so turn off interrupts until
  // we're back in user space, where usertrap() is correct.
  // 关中断：切换 stvec 前避免触发新陷阱（防止入口错误）
  intr_off();

  // send syscalls, interrupts, and exceptions to trampoline.S
  // 切换陷阱入口：用户态的陷阱跳转到蹦床页的 uservec
  w_stvec(TRAMPOLINE + (uservec - trampoline));

  // set up trapframe values that uservec will need when
  // the process next re-enters the kernel.
  // 填充 trapframe：uservec 后续需要这些信息来恢复内核态上下文
  p->trapframe->kernel_satp = r_satp();         // kernel page table // 内核页表（satp 寄存器值）
  p->trapframe->kernel_sp = p->kstack + PGSIZE; // process's kernel stack // 进程的内核栈顶
  p->trapframe->kernel_trap = (uint64)usertrap; // usertrap entrypoint // 用户态陷阱入口
  p->trapframe->kernel_hartid = r_tp();         // hartid for cpuid() // 核心 ID（cpuid() 用）

  // set up the registers that trampoline.S's sret will use
  // to get to user space.
  
  // set S Previous Privilege mode to User.
  // 配置 sstatus 寄存器：准备返回用户态
  unsigned long x = r_sstatus();
  x &= ~SSTATUS_SPP; // clear SPP to 0 for user mode // 清除 SPP 位（标记下一级为用户态）
  x |= SSTATUS_SPIE; // enable interrupts in user mode // 开启用户态中断
  w_sstatus(x);

  // set S Exception Program Counter to the saved user pc.
  // 恢复用户态的程序计数器（sepc = 保存的 epc）
  w_sepc(p->trapframe->epc);

  // tell trampoline.S the user page table to switch to.
  // 构造用户页表的 satp 值（MAKE_SATP 宏：页表基址 + ASID）
  uint64 satp = MAKE_SATP(p->pagetable);

  // jump to trampoline.S at the top of memory, which 
  // switches to the user page table, restores user registers,
  // and switches to user mode with sret.
  // 跳转到蹦床页的 userret 汇编函数：
  // 1. 切换到用户页表；2. 恢复用户寄存器；3. sret 返回用户态
  uint64 fn = TRAMPOLINE + (userret - trampoline);
  ((void (*)(uint64,uint64))fn)(TRAPFRAME, satp);
}

// interrupts and exceptions from kernel code go here via kernelvec,
// on whatever the current kernel stack is.
void 
kerneltrap()
{
  int which_dev = 0;
  uint64 sepc = r_sepc(); // 触发陷阱的内核指令地址
  uint64 sstatus = r_sstatus(); // 陷阱触发时的 sstatus
  uint64 scause = r_scause(); // 陷阱原因
  
  // 校验：必须来自内核态（SSTATUS_SPP=1）
  if((sstatus & SSTATUS_SPP) == 0)
    panic("kerneltrap: not from supervisor mode");
  // 校验：中断必须关闭（内核陷阱不支持嵌套）
  if(intr_get() != 0)
    panic("kerneltrap: interrupts enabled");

  // 处理设备中断
  if((which_dev = devintr()) == 0){
    // 未识别的陷阱（内核态异常，如页面错误、非法指令）→ panic
    printf("scause %p\n", scause);
    printf("sepc=%p stval=%p\n", r_sepc(), r_stval());
    panic("kerneltrap");
  }

  // give up the CPU if this is a timer interrupt.
  // 若为计时器中断，且当前进程正在运行 → 让出 CPU
  if(which_dev == 2 && myproc() != 0 && myproc()->state == RUNNING)
    yield();

  // the yield() may have caused some traps to occur,
  // so restore trap registers for use by kernelvec.S's sepc instruction.
  w_sepc(sepc);
  w_sstatus(sstatus);
}

void
clockintr()
{
  acquire(&tickslock);
  ticks++; // 时钟滴答数+1
  wakeup(&ticks); // 唤醒所有等待 ticks 的进程（如 sleep 系统调用）
  release(&tickslock);
}

// check if it's an external interrupt or software interrupt,
// and handle it.
// returns 2 if timer interrupt,
// 1 if other device,
// 0 if not recognized.
int
devintr()
{
  uint64 scause = r_scause();

  // 场景1：PLIC 外部中断（scause 最高位=1 表示中断，低8位=9 表示 supervisor 外部中断）
  if((scause & 0x8000000000000000L) &&
     (scause & 0xff) == 9){
    // this is a supervisor external interrupt, via PLIC.

    // irq indicates which device interrupted.
    // 向 PLIC（平台级中断控制器）申请中断号（识别哪个设备触发）
    int irq = plic_claim();

    // 处理 UART 中断（串口输入）
    if(irq == UART0_IRQ){
      uartintr();
    // 处理 virtio 磁盘中断
    } else if(irq == VIRTIO0_IRQ){
      virtio_disk_intr();
    // 未知外设中断
    } else if(irq){
      printf("unexpected interrupt irq=%d\n", irq);
    }

    // the PLIC allows each device to raise at most one
    // interrupt at a time; tell the PLIC the device is
    // now allowed to interrupt again.
    // 通知 PLIC：该设备中断已处理，可再次触发
    if(irq)
      plic_complete(irq);

    return 1;
    // 场景2：软件中断（计时器中断，scause=0x8000000000000001）
  } else if(scause == 0x8000000000000001L){
    // software interrupt from a machine-mode timer interrupt,
    // forwarded by timervec in kernelvec.S.

    if(cpuid() == 0){
      clockintr();
    }
    
    // acknowledge the software interrupt by clearing
    // the SSIP bit in sip.
    // 清除软件中断标记（SSIP 位），允许下次计时器中断
    w_sip(r_sip() & ~2);

    return 2;
  } else {
    return 0;
  }
}
