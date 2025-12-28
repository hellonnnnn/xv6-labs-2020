#include "param.h"
#include "types.h"
#include "memlayout.h"
#include "elf.h"
#include "riscv.h"
#include "defs.h"
#include "fs.h"

/*
 * the kernel's page table.
 */
pagetable_t kernel_pagetable; // 内核页表（全局唯一）

extern char etext[];  // kernel.ld sets this to end of kernel code. 内核代码段结束地址（kernel.ld 定义）

extern char trampoline[]; // trampoline.S 蹦床页起始地址（trampoline.S）

void
kvm_map_kernel(pagetable_t pagetable)
{
  // 2. 映射外设寄存器（UART/ VirtIO/ CLINT/ PLIC）：虚拟地址=物理地址，读写权限 = R/W
  // uart registers
  kvmmap(pagetable, UART0, UART0, PGSIZE, PTE_R | PTE_W);

  // virtio mmio disk interface
  kvmmap(pagetable, VIRTIO0, VIRTIO0, PGSIZE, PTE_R | PTE_W);

  // CLINT
  // kvmmap(pagetable, CLINT, CLINT, 0x10000, PTE_R | PTE_W);

  // PLIC
  kvmmap(pagetable, PLIC, PLIC, 0x400000, PTE_R | PTE_W);

  // 3. 映射内核代码段：只读+可执行，虚拟=物理
  // map kernel text executable and read-only.
  kvmmap(pagetable, KERNBASE, KERNBASE, (uint64)etext-KERNBASE, PTE_R | PTE_X);
  // 4. 映射内核数据段+物理RAM：读写权限，虚拟=物理
  // map kernel data and the physical RAM we'll make use of.
  kvmmap(pagetable, (uint64)etext, (uint64)etext, PHYSTOP-(uint64)etext, PTE_R | PTE_W);

  // map the trampoline for trap entry/exit to
  // the highest virtual address in the kernel.
  // 5. 映射蹦床页：虚拟地址=TRAMPOLINE，物理地址=trampoline，只读+可执行
  kvmmap(pagetable, TRAMPOLINE, (uint64)trampoline, PGSIZE, PTE_R | PTE_X);
}

pagetable_t
kvminit_newpgtbl()
{
  pagetable_t pagetable = (pagetable_t) kalloc();
  memset(pagetable, 0, PGSIZE);

  kvm_map_kernel(pagetable);
  
  return pagetable;
}

/*
 * create a direct-map page table for the kernel.
 */
void
kvminit()
{
  kernel_pagetable = kvminit_newpgtbl(); // 分配内核页表

  kvmmap(kernel_pagetable, CLINT, CLINT, 0x10000, PTE_R | PTE_W); // CLINT
  // 1. 分配1个页表页作为内核页表的根（Level 2）
  // kernel_pagetable = (pagetable_t) kalloc();
  // memset(kernel_pagetable, 0, PGSIZE);

  // 2. 映射外设寄存器（UART/ VirtIO/ CLINT/ PLIC）：虚拟地址=物理地址，读写权限 = R/W
  // uart registers
  // kvmmap(UART0, UART0, PGSIZE, PTE_R | PTE_W);

  // virtio mmio disk interface
  // kvmmap(VIRTIO0, VIRTIO0, PGSIZE, PTE_R | PTE_W);

  // CLINT
  // kvmmap(CLINT, CLINT, 0x10000, PTE_R | PTE_W);

  // PLIC
  // kvmmap(PLIC, PLIC, 0x400000, PTE_R | PTE_W);

  // 3. 映射内核代码段：只读+可执行，虚拟=物理
  // map kernel text executable and read-only.
  // kvmmap(KERNBASE, KERNBASE, (uint64)etext-KERNBASE, PTE_R | PTE_X);

  // 4. 映射内核数据段+物理RAM：读写权限，虚拟=物理
  // map kernel data and the physical RAM we'll make use of.
  // kvmmap((uint64)etext, (uint64)etext, PHYSTOP-(uint64)etext, PTE_R | PTE_W);

  // map the trampoline for trap entry/exit to
  // the highest virtual address in the kernel.
  // 5. 映射蹦床页：虚拟地址=TRAMPOLINE，物理地址=trampoline，只读+可执行
  // kvmmap(TRAMPOLINE, (uint64)trampoline, PGSIZE, PTE_R | PTE_X);
}

// Switch h/w page table register to the kernel's page table,
// and enable paging.
//切换到内核页表并启用分页
void
kvminithart()
{
  // 1. 将内核页表的物理地址写入satp寄存器（硬件页表基址寄存器）
  w_satp(MAKE_SATP(kernel_pagetable));
  // 2. 刷新TLB（快表），使新页表生效
  sfence_vma();
}

// Return the address of the PTE in page table pagetable
// that corresponds to virtual address va.  If alloc!=0,
// create any required page-table pages.
//
// The risc-v Sv39 scheme has three levels of page-table
// pages. A page-table page contains 512 64-bit PTEs.
// A 64-bit virtual address is split into five fields:
//   39..63 -- must be zero.
//   30..38 -- 9 bits of level-2 index.
//   21..29 -- 9 bits of level-1 index.
//   12..20 -- 9 bits of level-0 index.
//    0..11 -- 12 bits of byte offset within the page.
// 遍历页表，找到虚拟地址对应的 PTE（核心底层函数）
// PX(level, va)：宏，根据页表级别和虚拟地址计算索引；
// alloc：是否分配缺失的页表页（映射时设 1，查找时设 0）；
// PTE2PA/PA2PTE：PTE 与物理地址的转换宏（PTE 的低 44 位存储物理页号）。
pte_t *
walk(pagetable_t pagetable, uint64 va, int alloc)
{
  if(va >= MAXVA) 
    panic("walk"); // 虚拟地址越界

  // 遍历Level 2 → Level 1 → Level 0（三级页表）
  for(int level = 2; level > 0; level--) {
    // 取当前级别的PTE（PX宏计算索引）
    pte_t *pte = &pagetable[PX(level, va)];
    if(*pte & PTE_V) {
      // PTE有效：跳转到下一级页表
      pagetable = (pagetable_t)PTE2PA(*pte);
    } else {
      // PTE无效：若alloc=1则分配新页表页，否则返回NULL
      if(!alloc || (pagetable = (pde_t*)kalloc()) == 0)
        return 0;
      memset(pagetable, 0, PGSIZE);
      *pte = PA2PTE(pagetable) | PTE_V; // 标记PTE有效，指向新页表页
    }
  }
  // 返回Level 0的PTE（最终映射物理页的PTE）的指针
  return &pagetable[PX(0, va)];
}

// Look up a virtual address, return the physical address,
// or 0 if not mapped.
// Can only be used to look up user pages.
// 查找用户虚拟地址对应的物理地址（仅用户页表）
uint64
walkaddr(pagetable_t pagetable, uint64 va)
{
  pte_t *pte;
  uint64 pa;

  if(va >= MAXVA)
    return 0;

  pte = walk(pagetable, va, 0); // 不分配新页表页
   // 无效/未映射/非用户可访问，返回0
  if(pte == 0)
    return 0;
  if((*pte & PTE_V) == 0)
    return 0;
  if((*pte & PTE_U) == 0)
    return 0;
  pa = PTE2PA(*pte); // 转换为物理地址，目前后12位为0，后续加上页内偏移
  return pa;
}

// add a mapping to the kernel page table.
// only used when booting.
// does not flush TLB or enable paging.
// 内核页表映射封装（仅启动时用）
void
kvmmap(pagetable_t pagetable, uint64 va, uint64 pa, uint64 sz, int perm)
{
  if(mappages(pagetable, va, sz, pa, perm) != 0)
    panic("kvmmap");
}

// translate a kernel virtual address to
// a physical address. only needed for
// addresses on the stack.
// assumes va is page aligned.
// 内核虚拟地址→物理地址转换（仅栈地址）
uint64
kvmpa(pagetable_t pagetable, uint64 va)
{
  uint64 off = va % PGSIZE;
  pte_t *pte;
  uint64 pa;
  
  pte = walk(pagetable, va, 0);
  if(pte == 0)
    panic("kvmpa");
  if((*pte & PTE_V) == 0)
    panic("kvmpa");
  pa = PTE2PA(*pte);
  return pa+off; // 返回物理地址+偏移
}

// Create PTEs for virtual addresses starting at va that refer to
// physical addresses starting at pa. va and size might not
// be page-aligned. Returns 0 on success, -1 if walk() couldn't
// allocate a needed page-table page.
// 创建虚拟地址到物理地址的映射(通用), va:起始虚拟地址, size:映射大小, pa:起始物理地址, perm:权限位
int
mappages(pagetable_t pagetable, uint64 va, uint64 size, uint64 pa, int perm)
{
  uint64 a, last;
  pte_t *pte;

  a = PGROUNDDOWN(va); // 虚拟地址向下对齐到页边界
  last = PGROUNDDOWN(va + size - 1); // 结束地址对齐
  for(;;){
    if((pte = walk(pagetable, a, 1)) == 0) // 找PTE，分配缺失页表
      return -1;
    if(*pte & PTE_V)
      panic("remap"); // 禁止重复映射（防止覆盖）
    // 设置PTE：物理地址+权限+有效位
    *pte = PA2PTE(pa) | perm | PTE_V;
    if(a == last)
      break;
    a += PGSIZE;
    pa += PGSIZE;
  }
  return 0;
}

// Remove npages of mappings starting from va. va must be
// page-aligned. The mappings must exist.
// Optionally free the physical memory.
// 解映射并可选释放物理页
void
uvmunmap(pagetable_t pagetable, uint64 va, uint64 npages, int do_free)
{
  uint64 a;
  pte_t *pte;

  if((va % PGSIZE) != 0)
    panic("uvmunmap: not aligned");

  for(a = va; a < va + npages*PGSIZE; a += PGSIZE){
    if((pte = walk(pagetable, a, 0)) == 0)
      panic("uvmunmap: walk");
    if((*pte & PTE_V) == 0)
      panic("uvmunmap: not mapped");
    if(PTE_FLAGS(*pte) == PTE_V)
      panic("uvmunmap: not a leaf"); // 不是叶子PTE（映射物理页）
    if(do_free){
      uint64 pa = PTE2PA(*pte);
      kfree((void*)pa);
    }
    *pte = 0; // 清空PTE（标记无效）
  }
}

// create an empty user page table.
// returns 0 if out of memory.
// 创建空的用户页表 
pagetable_t
uvmcreate()
{
  pagetable_t pagetable;
  pagetable = (pagetable_t) kalloc(); // 分配根页表页（Level 2）
  if(pagetable == 0)
    return 0;
  memset(pagetable, 0, PGSIZE);
  return pagetable;
}

// Load the user initcode into address 0 of pagetable,
// for the very first process.
// sz must be less than a page.
void
uvminit(pagetable_t pagetable, uchar *src, uint sz)
{
  char *mem;

  if(sz >= PGSIZE)
    panic("inituvm: more than a page");
  mem = kalloc();
  memset(mem, 0, PGSIZE);
  mappages(pagetable, 0, PGSIZE, (uint64)mem, PTE_W|PTE_R|PTE_X|PTE_U);
  memmove(mem, src, sz);
}

// Allocate PTEs and physical memory to grow process from oldsz to
// newsz, which need not be page aligned.  Returns new size or 0 on error.
// 分配用户页表内存（通用）, oldsz:旧大小, newsz:新大小, sbrk调用时用
uint64
uvmalloc(pagetable_t pagetable, uint64 oldsz, uint64 newsz)
{
  char *mem;
  uint64 a;

  if(newsz < oldsz) 
    return oldsz; // 缩容走uvmdealloc

  oldsz = PGROUNDUP(oldsz);// 旧大小对齐到页边界
  // 逐页分配物理页并创建映射
  for(a = oldsz; a < newsz; a += PGSIZE){
    mem = kalloc(); // 分配物理页
    if(mem == 0){ // 分配失败：释放已分配的物理页
      uvmdealloc(pagetable, a, oldsz);
      return 0;
    }
    memset(mem, 0, PGSIZE);
    // 创建映射：用户可访问（PTE_U）+ 读写执行（PTE_W|PTE_X|PTE_R）
    if(mappages(pagetable, a, PGSIZE, (uint64)mem, PTE_W|PTE_X|PTE_R|PTE_U) != 0){
      kfree(mem);
      uvmdealloc(pagetable, a, oldsz); // 失败的话释放已分配的物理页
      return 0;
    }
  }
  return newsz;
}

// Deallocate user pages to bring the process size from oldsz to
// newsz.  oldsz and newsz need not be page-aligned, nor does newsz
// need to be less than oldsz.  oldsz can be larger than the actual
// process size.  Returns the new process size.
// 缩容用户地址空间（调用 uvmunmap）
uint64
uvmdealloc(pagetable_t pagetable, uint64 oldsz, uint64 newsz)
{
  if(newsz >= oldsz)
    return oldsz;

  if(PGROUNDUP(newsz) < PGROUNDUP(oldsz)){
    int npages = (PGROUNDUP(oldsz) - PGROUNDUP(newsz)) / PGSIZE;
    uvmunmap(pagetable, PGROUNDUP(newsz), npages, 1);
  }

  return newsz;
}

// Recursively free page-table pages.
// All leaf mappings must already have been removed.
void
freewalk(pagetable_t pagetable)
{
  // there are 2^9 = 512 PTEs in a page table.
  // 遍历512个PTE
  for(int i = 0; i < 512; i++){
    pte_t pte = pagetable[i];
    if((pte & PTE_V) && (pte & (PTE_R|PTE_W|PTE_X)) == 0){
      // this PTE points to a lower-level page table.
      // PTE有效且是指向子页表的指针：递归释放子页表
      uint64 child = PTE2PA(pte);
      freewalk((pagetable_t)child);
      pagetable[i] = 0;
    } else if(pte & PTE_V){
      panic("freewalk: leaf"); // 叶子PTE未提前释放（bug）
    }
  }
  kfree((void*)pagetable); // 释放当前页表页
}

void
kvm_free_kernelpgtbl(pagetable_t pagetable)
{
   for(int i = 0; i < 512; i++){
    pte_t pte = pagetable[i];
    if((pte & PTE_V) && (pte & (PTE_R|PTE_W|PTE_X)) == 0){
      uint64 child = PTE2PA(pte);
      kvm_free_kernelpgtbl((pagetable_t)child);
      pagetable[i] = 0;
    }
  }
  kfree((void*)pagetable); // 释放当前页表页
}

// Free user memory pages,
// then free page-table pages.
// 释放用户页表及所有物理页
void
uvmfree(pagetable_t pagetable, uint64 sz)
{
  if(sz > 0)
    uvmunmap(pagetable, 0, PGROUNDUP(sz)/PGSIZE, 1); // 释放用户物理页
  freewalk(pagetable); // 递归释放页表页
}

// Given a parent process's page table, copy
// its memory into a child's page table.
// Copies both the page table and the
// physical memory.
// returns 0 on success, -1 on failure.
// frees any allocated pages on failure.
// 页表拷贝（uvmcopy）：fork 时复制父进程内存
// 核心逻辑：为子进程分配新物理页 → 拷贝父进程数据 → 创建映射；
// xv6 无「写时复制（COW）」：fork 时直接拷贝所有物理页，简单但效率低（真实 OS 会用 COW 优化）。
int
uvmcopy(pagetable_t old, pagetable_t new, uint64 sz)
{
  pte_t *pte;
  uint64 pa, i;
  uint flags;
  char *mem;

  for(i = 0; i < sz; i += PGSIZE){
    if((pte = walk(old, i, 0)) == 0)
      panic("uvmcopy: pte should exist");
    if((*pte & PTE_V) == 0) // 父进程PTE无效,叶子 PTE（Level 0）：直接映射物理页，标志位除了 PTE_V，还会有 PTE_R/W/X/U 至少一个（比如 PTE_V | PTE_R | PTE_U）；
    // 非叶子 PTE（Level 2/1）：指向子页表，标志位只有 PTE_V（无任何权限位），因为它只是 “页表的指针”，不是映射物理页。
      panic("uvmcopy: page not present");
    pa = PTE2PA(*pte); // 父进程物理地址
    flags = PTE_FLAGS(*pte); // 父进程PTE权限
    if((mem = kalloc()) == 0) // 为子进程分配新物理页
      goto err;
    memmove(mem, (char*)pa, PGSIZE); // 拷贝父进程数据到子进程物理页
    // 子进程创建映射：相同虚拟地址，新物理页，相同权限
    if(mappages(new, i, PGSIZE, (uint64)mem, flags) != 0){
      kfree(mem);
      goto err;
    }
  }
  return 0;

 err: // 失败回滚：释放子进程已分配的页
  uvmunmap(new, 0, i / PGSIZE, 1);
  return -1;
}

void
u2kvmcopy(pagetable_t pagetable, pagetable_t kernelpt, uint64 oldsz, uint64 newsz){
  pte_t *pte_from, *pte_to;
  oldsz = PGROUNDUP(oldsz);
  for (uint64 i = oldsz; i < newsz; i += PGSIZE){
    if((pte_from = walk(pagetable, i, 0)) == 0)
      panic("u2kvmcopy: src pte does not exist");
    if((pte_to = walk(kernelpt, i, 1)) == 0)
      panic("u2kvmcopy: pte walk failed");
    uint64 pa = PTE2PA(*pte_from);
    uint flags = (PTE_FLAGS(*pte_from)) & (~PTE_U);
    *pte_to = PA2PTE(pa) | flags;
  }
}

// mark a PTE invalid for user access.
// used by exec for the user stack guard page.
// 清除 PTE_U 标志（栈保护页）
void
uvmclear(pagetable_t pagetable, uint64 va)
{
  pte_t *pte;
  
  pte = walk(pagetable, va, 0);
  if(pte == 0)
    panic("uvmclear");
  *pte &= ~PTE_U; // 清除用户可访问标志，变为内核专属（用户访问触发页故障）
}

// Copy from kernel to user.
// Copy len bytes from src to virtual address dstva in a given page table.
// Return 0 on success, -1 on error.
// 内核 → 用户态拷贝（如系统调用返回数据）
int
copyout(pagetable_t pagetable, uint64 dstva, char *src, uint64 len)
{
  uint64 n, va0, pa0;

  while(len > 0){
    va0 = PGROUNDDOWN(dstva);
    pa0 = walkaddr(pagetable, va0);
    if(pa0 == 0)
      return -1;
    n = PGSIZE - (dstva - va0);
    if(n > len)
      n = len;
    memmove((void *)(pa0 + (dstva - va0)), src, n);

    len -= n;
    src += n;
    dstva = va0 + PGSIZE;
  }
  return 0;
}

// Copy from user to kernel.
// Copy len bytes to dst from virtual address srcva in a given page table.
// Return 0 on success, -1 on error.
int
copyin(pagetable_t pagetable, char *dst, uint64 srcva, uint64 len)
{
  // uint64 n, va0, pa0;

  // while(len > 0){
  //   va0 = PGROUNDDOWN(srcva);
  //   pa0 = walkaddr(pagetable, va0);
  //   if(pa0 == 0)
  //     return -1;
  //   n = PGSIZE - (srcva - va0);
  //   if(n > len)
  //     n = len;
  //   memmove(dst, (void *)(pa0 + (srcva - va0)), n);

  //   len -= n;
  //   dst += n;
  //   srcva = va0 + PGSIZE;
  // }
  // return 0;
  return copyin_new(pagetable, dst, srcva, len); // 新实现
}

// Copy a null-terminated string from user to kernel.
// Copy bytes to dst from virtual address srcva in a given page table,
// until a '\0', or max.
// Return 0 on success, -1 on error.
int
copyinstr(pagetable_t pagetable, char *dst, uint64 srcva, uint64 max)
{
  // uint64 n, va0, pa0;
  // int got_null = 0;

  // while(got_null == 0 && max > 0){
  //   va0 = PGROUNDDOWN(srcva);
  //   pa0 = walkaddr(pagetable, va0);
  //   if(pa0 == 0)
  //     return -1;
  //   n = PGSIZE - (srcva - va0);
  //   if(n > max)
  //     n = max;

  //   char *p = (char *) (pa0 + (srcva - va0));
  //   while(n > 0){
  //     if(*p == '\0'){
  //       *dst = '\0';
  //       got_null = 1;
  //       break;
  //     } else {
  //       *dst = *p;
  //     }
  //     --n;
  //     --max;
  //     p++;
  //     dst++;
  //   }

  //   srcva = va0 + PGSIZE;
  // }
  // if(got_null){
  //   return 0;
  // } else {
  //   return -1;
  // }
  return copyinstr_new(pagetable, dst, srcva, max); // 新实现
}

void
_vmprint(pagetable_t pagetable, int level)
{
  // 遍历512个PTE
  for(int i = 0; i < 512; i++){
    pte_t pte = pagetable[i];

    if(pte & PTE_V){
      printf("..");
      for(int j = 0; j < level; j++)
        printf(" ..");
      printf("%d: pte %p pa %p\n", i, pte, PTE2PA(pte));

      if((pte & (PTE_R|PTE_W|PTE_X)) == 0){
        // this PTE points to a lower-level page table.
        uint64 child = PTE2PA(pte);
        _vmprint((pagetable_t)child, level + 1);
      }
    }
  }
}

void
vmprint(pagetable_t pagetable){
  printf("page table %p\n", pagetable);
  _vmprint(pagetable, 0);
}