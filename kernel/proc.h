//用于内核态下的进程上下文切换(如调度器切换进程时)
struct context {
  uint64 ra; // 返回地址（函数调用的返回位置）
  uint64 sp; // 栈指针

  // callee-saved（被调用者保存的寄存器，RISC-V的s0-s11）
  uint64 s0;
  uint64 s1;
  uint64 s2;
  uint64 s3;
  uint64 s4;
  uint64 s5;
  uint64 s6;
  uint64 s7;
  uint64 s8;
  uint64 s9;
  uint64 s10;
  uint64 s11;
};

// Per-CPU state.
struct cpu {
  struct proc *proc;          // 该CPU上当前运行的进程（NULL表示无进程）
  struct context context;     // 调度器的上下文：swtch()跳转到这里进入调度器
  int noff;                   // push_off()的嵌套深度（关闭中断的次数）
  int intena;                 // push_off()之前，中断是否处于启用状态
};

extern struct cpu cpus[NCPU]; // 所有CPU的状态数组（NCPU是xv6定义的最大CPU数）

// per-process data for the trap handling code in trampoline.S.
// sits in a page by itself just under the trampoline page in the
// user page table. not specially mapped in the kernel page table.
// the sscratch register points here.
// uservec in trampoline.S saves user registers in the trapframe,
// then initializes registers from the trapframe's
// kernel_sp, kernel_hartid, kernel_satp, and jumps to kernel_trap.
// usertrapret() and userret in trampoline.S set up
// the trapframe's kernel_*, restore user registers from the
// trapframe, switch to the user page table, and enter user space.
// the trapframe includes callee-saved user registers like s0-s11 because the
// return-to-user path via usertrapret() doesn't return through
// the entire kernel call stack.
//陷阱帧（用户态与内核态的桥梁）用于保存用户态的寄存器状态，以及内核态处理陷阱 / 中断所需的核心信息
struct trapframe {
  /*   0 */ uint64 kernel_satp;   // 内核页表（切换到内核态时使用的页表）
  /*   8 */ uint64 kernel_sp;     // 进程的内核栈顶（内核态的栈指针）
  /*  16 */ uint64 kernel_trap;   // 内核陷阱处理函数入口（usertrap()）
  /*  24 */ uint64 epc;           // 保存的用户态程序计数器（陷阱发生时的指令地址）
  /*  32 */ uint64 kernel_hartid; // 保存的内核hartid（CPU的ID）
  /*  40 */ uint64 ra;            // 以下是所有用户态寄存器（完整保存）
  /*  48 */ uint64 sp;
  /*  56 */ uint64 gp;
  /*  64 */ uint64 tp;
  /*  72 */ uint64 t0;
  /*  80 */ uint64 t1;
  /*  88 */ uint64 t2;
  /*  96 */ uint64 s0;
  /* 104 */ uint64 s1;
  /* 112 */ uint64 a0;
  /* 120 */ uint64 a1;
  /* 128 */ uint64 a2;
  /* 136 */ uint64 a3;
  /* 144 */ uint64 a4;
  /* 152 */ uint64 a5;
  /* 160 */ uint64 a6;
  /* 168 */ uint64 a7;
  /* 176 */ uint64 s2;
  /* 184 */ uint64 s3;
  /* 192 */ uint64 s4;
  /* 200 */ uint64 s5;
  /* 208 */ uint64 s6;
  /* 216 */ uint64 s7;
  /* 224 */ uint64 s8;
  /* 232 */ uint64 s9;
  /* 240 */ uint64 s10;
  /* 248 */ uint64 s11;
  /* 256 */ uint64 t3;
  /* 264 */ uint64 t4;
  /* 272 */ uint64 t5;
  /* 280 */ uint64 t6;
};
//核心作用与特点：
// 存储位置：位于用户页表中，在trampoline页（用户态与内核态的跳板页）下方，未被内核页表直接映射；
// 陷阱处理流程：
// 用户态触发陷阱（如系统调用、中断）时，trampoline.S中的uservec会将用户态所有寄存器保存到trapframe中；
// 加载trapframe中的kernel_satp（内核页表）、kernel_sp（内核栈）等信息，跳转到kernel_trap（usertrap()）处理陷阱；
// 陷阱处理完成后，usertrapret()会从trapframe恢复用户态寄存器，切换回用户页表，回到用户态继续执行；
// 完整保存用户态寄存器：包括调用者保存的寄存器（t0-t6、a0-a7）和被调用者保存的寄存器（s0-s11），确保用户态程序恢复后能正常执行。

enum procstate { UNUSED, SLEEPING, RUNNABLE, RUNNING, ZOMBIE };
//UNUSED	进程结构体未被使用（空闲状态）
//SLEEPING	进程处于睡眠状态（等待某个事件，如 I/O 完成、sleep 时间到，不会被调度）
//RUNNABLE	进程就绪（已准备好运行，等待 CPU 调度）
//RUNNING	进程正在 CPU 上运行（当前占用 CPU 资源）
//ZOMBIE	进程已退出，但父进程尚未调用wait回收其资源（仅保留退出状态等信息）

// Per-process state
struct proc {
  struct spinlock lock;        // 自旋锁：保护该结构体的并发访问（多核环境下的同步）

  // 以下字段需要持有p->lock才能访问（并发安全）
  enum procstate state;        // 进程状态（UNUSED/SLEEPING等）
  struct proc *parent;         // 父进程（用于进程退出时的资源回收）
  void *chan;                  // 睡眠通道：非空表示进程正在等待某个事件（如管道、锁）
  int killed;                  // 非零表示进程被杀死（需要退出）
  int xstate;                  // 退出状态：返回给父进程的wait()
  int pid;                     // 进程ID（唯一标识进程）

  // 以下字段是进程私有，无需持有lock（仅当前进程访问）
  uint64 kstack;               // 进程内核栈的虚拟地址（每个进程有独立的内核栈）
  uint64 sz;                   // 进程内存大小（字节，包括用户态内存）
  pagetable_t pagetable;       // 进程的用户页表（用户态地址空间）
  struct trapframe *trapframe; // 指向该进程的trapframe（用户态/内核态切换用）
  struct context context;      // 进程的内核上下文：swtch()跳转到这里运行进程
  struct file *ofile[NOFILE];  // 进程打开的文件描述符表（NOFILE是最大打开文件数）
  struct inode *cwd;           // 进程的当前工作目录
  char name[16];               // 进程名（调试用）
  uint64 kama_syscall_trace;   // 【扩展字段】用于trace实验：系统调用跟踪掩码（你添加的字段）
};