#include "types.h"
#include "riscv.h"
#include "defs.h"
#include "param.h"
#include "spinlock.h"
#include "proc.h"
#include "fs.h"
#include "sleeplock.h"
#include "file.h"

#define PIPESIZE 512 // 管道缓冲区大小（环形）

struct pipe {
  struct spinlock lock; // 保护管道所有字段的自旋锁
  char data[PIPESIZE];  // 管道数据缓冲区
  uint nread;           // 累计读取的总字节数（非环形）
  uint nwrite;          // 累计写入的总字节数（非环形）
  int readopen;         // 读端是否打开（防止写端写入无读者）
  int writeopen;        // 写端是否打开（防止读端读取无写者）
};

int
pipealloc(struct file **f0, struct file **f1)
{
  struct pipe *pi;

  pi = 0;
  *f0 = *f1 = 0;
  // 1. 分配两个文件对象（分别对应读端/写端），并初始化
  if((*f0 = filealloc()) == 0 || (*f1 = filealloc()) == 0)
    goto bad; // 分配失败，跳转到错误处理
  // 2. 分配管道结构体内存
  if((pi = (struct pipe*)kalloc()) == 0)
    goto bad; // 分配失败，跳转到错误处理
  pi->readopen = 1; // 读端初始为打开状态
  pi->writeopen = 1; // 写端初始为打开状态
  pi->nwrite = 0; // 累计写入字节数初始为0
  pi->nread = 0;   // 累计读取字节数初始为0
  initlock(&pi->lock, "pipe"); // 初始化自旋锁
  (*f0)->type = FD_PIPE; // 文件类型为管道
  (*f0)->readable = 1; // 读端可读
  (*f0)->writable = 0; // 读端不可写
  (*f0)->pipe = pi; // 读端指向管道结构体
  (*f1)->type = FD_PIPE; // 文件类型为管道
  (*f1)->readable = 0; // 写端不可读
  (*f1)->writable = 1; // 写端可写
  (*f1)->pipe = pi; // 写端指向管道结构体
  return 0;

 bad:
  if(pi)
    kfree((char*)pi);
  if(*f0)
    fileclose(*f0);
  if(*f1)
    fileclose(*f1);
  return -1;
}

void
pipeclose(struct pipe *pi, int writable)
{
  acquire(&pi->lock);  // 加锁：保护管道状态修改
  if(writable){        // 关闭的是写端
    pi->writeopen = 0; // 标记写端为关闭状态
    wakeup(&pi->nread); // 唤醒在&pi->nread上休眠的读进程（读进程可能在等数据）
  } else {             // 关闭的是读端
    pi->readopen = 0;  // 标记读端为关闭状态
    wakeup(&pi->nwrite); // 唤醒在&pi->nwrite上休眠的写进程（写进程可能在等缓冲区空闲）
  }
  // 读端和写端都关闭：释放管道内存（无引用）
  if(pi->readopen == 0 && pi->writeopen == 0){
    release(&pi->lock);  // 先释放锁（kfree不持有锁）
    kfree((char*)pi);    // 释放管道结构体内存
  } else
    release(&pi->lock);  // 仅关闭一端，释放锁即可
}

int
pipewrite(struct pipe *pi, uint64 addr, int n)
{
  int i;
  char ch;
  struct proc *pr = myproc();

  acquire(&pi->lock);
  for(i = 0; i < n; i++){
    // 缓冲区满，等待读端读取数据以腾出空间
    while(pi->nwrite == pi->nread + PIPESIZE){  //DOC: pipewrite-full
      // 读端已关闭 或 进程被杀死：终止写入
      if(pi->readopen == 0 || pr->killed){
        release(&pi->lock);
        return -1;
      }
      wakeup(&pi->nread); // 先唤醒读进程（可能有读进程等数据）
      sleep(&pi->nwrite, &pi->lock); // 休眠在&pi->nwrite，等读进程唤醒
    }
    // 从用户空间复制1个字节到内核（ch）
    if(copyin(pr->pagetable, &ch, addr + i, 1) == -1)
      break;
    // 写入到环形缓冲区：nwrite%PIPESIZE计算环形索引
    pi->data[pi->nwrite++ % PIPESIZE] = ch;
  }
  wakeup(&pi->nread); // 唤醒读进程，通知有新数据可读
  release(&pi->lock); // 释放锁
  return i;
}

int
piperead(struct pipe *pi, uint64 addr, int n)
{
  int i;
  struct proc *pr = myproc();
  char ch;

  acquire(&pi->lock);
  while(pi->nread == pi->nwrite && pi->writeopen){  //DOC: pipe-empty
    if(pr->killed){
      release(&pi->lock);
      return -1;
    }
    sleep(&pi->nread, &pi->lock); //DOC: piperead-sleep
  }
  // 循环读取n个字节（或直到缓冲区空）
  for(i = 0; i < n; i++){  //DOC: piperead-copy
    if(pi->nread == pi->nwrite)
      break;
    ch = pi->data[pi->nread++ % PIPESIZE];
    if(copyout(pr->pagetable, addr + i, &ch, 1) == -1)
      break;
  }
  wakeup(&pi->nwrite);  //DOC: piperead-wakeup
  release(&pi->lock);
  return i;
}
