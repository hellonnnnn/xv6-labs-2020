// Physical memory allocator, for user processes,
// kernel stacks, page-table pages,
// and pipe buffers. Allocates whole 4096-byte pages.

#include "types.h" // 基础类型定义（如uint64）
#include "param.h" // 系统参数（如PGSIZE=4096）
#include "memlayout.h" // 内存布局定义（如PHYSTOP）
#include "spinlock.h" // 自旋锁
#include "riscv.h" // RISC-V相关定义
#include "defs.h" // 通用函数声明（如panic、memset）

void freerange(void *pa_start, void *pa_end);

// 内核结束地址：由链接脚本kernel.ld定义，是物理内存分配的起始点
extern char end[]; // first address after kernel.
                   // defined by kernel.ld.

// 空闲链表节点：存储在空闲页自身的内存中（空闲页无其他数据，无冲突）
struct run {
  struct run *next;
};

// 内存分配器核心控制结构：包含自旋锁+空闲链表头
struct {
  struct spinlock lock; // 自旋锁，所有对 freelist 的修改（kalloc/kfree）都需先加锁，防止多核 CPU 竞争导致链表错乱。
  struct run *freelist;
} kmem;

// 初始化内存分配器，xv6 启动时 main 函数调用 kinit
void
kinit()
{
  initlock(&kmem.lock, "kmem"); // 初始化自旋锁（命名为"kmem"，便于调试）
  freerange(end, (void*)PHYSTOP); // 将内核结束地址到物理内存上限的所有内存加入空闲链表
}

void
freerange(void *pa_start, void *pa_end)
{
  char *p;
  // 1. 4KB对齐：确保起始地址是PGSIZE的倍数（PTE仅支持对齐的物理地址）
  p = (char*)PGROUNDUP((uint64)pa_start); // PGROUNDUP：宏定义（(x + PGSIZE - 1) & ~(PGSIZE - 1)），将地址向上对齐到最近的 4KB 边界；
  // 2. 遍历范围：以PGSIZE为步长，逐页调用kfree加入空闲链表
  // 遍历逻辑：从对齐后的起始地址开始，每次步进 4KB，直到接近 pa_end（PHYSTOP），确保只处理完整的 4KB 页。
  for(; p + PGSIZE <= (char*)pa_end; p += PGSIZE)
    kfree(p);
}

// Free the page of physical memory pointed at by v,
// which normally should have been returned by a
// call to kalloc().  (The exception is when
// initializing the allocator; see kinit above.)
void
kfree(void *pa)
{
  struct run *r;

  // 1. 合法性校验：防止释放非法地址（如内核地址、未对齐地址、超出物理内存范围）
  if(((uint64)pa % PGSIZE) != 0 || (char*)pa < end || (uint64)pa >= PHYSTOP)
    panic("kfree");

  // Fill with junk to catch dangling refs.
  // 2. 填充垃圾值（0x01）：暴露悬空引用（使用已释放页的代码会读到无效值，加速崩溃）
  memset(pa, 1, PGSIZE);

  // 3. 转换地址类型：将物理地址转为空闲链表节点指针
  r = (struct run*)pa;

  // 4. 加锁操作：保证链表修改的原子性
  acquire(&kmem.lock);
  // 5. 将节点插入空闲链表头部
  r->next = kmem.freelist;
  kmem.freelist = r;
  release(&kmem.lock); // 6. 解锁
}

// Allocate one 4096-byte page of physical memory.
// Returns a pointer that the kernel can use.
// Returns 0 if the memory cannot be allocated.
void *
kalloc(void)
{
  struct run *r;

  acquire(&kmem.lock);
  r = kmem.freelist;
  if(r)
    kmem.freelist = r->next;
  release(&kmem.lock);

  // 填充垃圾值（0x05）：防止前一个使用者的敏感数据泄露
  if(r)
    memset((char*)r, 5, PGSIZE); // fill with junk
  //返回值：成功返回物理页的内核虚拟地址（因 xv6 内核采用 “虚拟地址 = 物理地址” 的直接映射，该地址等价于物理地址），失败返回 NULL（内存耗尽时内核通常会 panic）。
  return (void*)r;
}
