// Droidmony's drivers/link.h (AGPL-3.0) for Harbor's kernel. Buffers that can be shown come from the kernel over the display socket (kernel/msh.c)
// as IOSurfaces; everything else is plain shared memory from it too. Fences are the kernel's: an ioctl on the display socket gives a sync file
// that is over once the frame of that number is on the screen. There is no KGSL, no Mali and no dma-buf heap on an iPhone.
#pragma once
#include "disp.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sched.h>
#include <time.h>
#include <unistd.h>
#include <dlfcn.h>
#ifdef SYSTEM_NEW
void*operator new(size_t n); void operator delete(void*p)noexcept;
#else
void*operator new(size_t n){ return calloc(1,n); } void operator delete(void*p)noexcept{ free(p); } void operator delete(void*p,size_t)noexcept{ free(p); }
#endif
#define EXPORT extern "C" __attribute__((visibility("default")))
struct Lock { u32 v=0; void lock(){ for(int i=0;__atomic_exchange_n(&v,1,__ATOMIC_ACQUIRE);i++)if(i>200)sched_yield(); } void unlock(){ __atomic_store_n(&v,0,__ATOMIC_RELEASE); } };
struct NB { u32 id; u64 off,size; u32 w,h,stride,fmt; u64 usage; }; // off: the inode, which names the memory in every process
struct PL { NB nb; int dst[4],crop[4]; u32 alpha,blend,flags,color; };
struct BufferHandle { int fd,width,stride,height,size,format; u64 usage; void*virAddr; u64 phyAddr; u32 reserveFds,reserveInts; int reserve[]; };
struct Ctx { int s=-1; u64 submits=0,done=0; }; static Ctx X; static Lock Xl;
static u64 now(){ timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return t.tv_sec*1000000000ull+t.tv_nsec; }
static bool d_send(int s,const DMsg&m,size_t n,const int*fds,int nf){ iovec v={(void*)&m,n}; alignas(8) char c[CMSG_SPACE(4*(D_MAXL+1))]; msghdr h; memset(&h,0,sizeof h); h.msg_iov=&v; h.msg_iovlen=1; if(nf){ memset(c,0,sizeof c); h.msg_control=c; h.msg_controllen=CMSG_SPACE(4*nf); cmsghdr*q=CMSG_FIRSTHDR(&h); q->cmsg_level=SOL_SOCKET; q->cmsg_type=SCM_RIGHTS; q->cmsg_len=CMSG_LEN(4*nf); memcpy(CMSG_DATA(q),fds,4*nf); } ssize_t r; do r=sendmsg(s,&h,MSG_NOSIGNAL); while(r<0&&errno==EINTR); return r==(ssize_t)n; }
static bool d_recv(int s,DMsg&m,int*fd){ iovec v={&m,sizeof m}; alignas(8) char c[CMSG_SPACE(16)]; msghdr h; memset(&h,0,sizeof h); h.msg_iov=&v; h.msg_iovlen=1; h.msg_control=c; h.msg_controllen=sizeof c; ssize_t r; do r=recvmsg(s,&h,MSG_CMSG_CLOEXEC); while(r<0&&errno==EINTR); if(fd)*fd=-1; if(r<(ssize_t)D_HEAD)return false; for(cmsghdr*q=CMSG_FIRSTHDR(&h);q;q=CMSG_NXTHDR(&h,q))if(q->cmsg_type==SCM_RIGHTS){ int f; memcpy(&f,CMSG_DATA(q),4); if(fd)*fd=f; else close(f); } return true; }
static int d_connect(){ int s=socket(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC,0); if(s<0)return -1; sockaddr_un a; memset(&a,0,sizeof a); a.sun_family=AF_UNIX; strcpy(a.sun_path,MSHDISP); if(connect(s,(sockaddr*)&a,offsetof(sockaddr_un,sun_path)+strlen(MSHDISP)+1)){ close(s); return -1; } return s; }
static bool up(){ if(X.s>=0)return true; Xl.lock(); if(X.s<0)X.s=d_connect(); Xl.unlock(); return X.s>=0; }
static bool nb_from(const BufferHandle*h,NB*n){ struct stat st; if(!h||h->fd<0||fstat(h->fd,&st))return false; *n=NB{1,(u64)st.st_ino,(u64)h->size,(u32)h->width,(u32)h->height,(u32)h->stride,(u32)h->format,h->usage}; return true; }
// ---- fences ----
static bool fences(){ return true; }
#define MSH_FENCE _IOWR('M',1,u64)
static int seq_fd(u64 seq){ if(__atomic_load_n(&X.done,__ATOMIC_ACQUIRE)>=seq||X.s<0)return -1; u64 v=seq; return ioctl(X.s,MSH_FENCE,&v)?-1:(int)v; }
static void seq_done(u64 seq){ Xl.lock(); if(seq>X.done)__atomic_store_n(&X.done,seq,__ATOMIC_RELEASE); Xl.unlock(); }
// ---- buffers ----
static int ask_alloc(DMsg&m){ if(!up())return -1; int fd=-1; static Lock l; l.lock(); bool ok=d_send(X.s,m,D_HEAD,nullptr,0)&&d_recv(X.s,m,&fd)&&fd>=0; l.unlock(); return ok?fd:-1; }
static int plain_alloc(u64 n){ DMsg m; memset(&m,0,D_HEAD); m.type=D_PLAIN; m.size=(n+4095)&~4095ull; return ask_alloc(m); }
static int screen_alloc(u32 w,u32 h,u32 fmt,u64 usage,u32 stride,u64 size){ if(!d_screen(fmt,usage))return -1; DMsg m; memset(&m,0,D_HEAD); m.type=D_ALLOC; m.w=(int)w; m.h=(int)h; m.fmt=fmt; m.usage=usage; m.stride=stride; m.size=size; return ask_alloc(m); }
static void screen_free(int fd,u32 fmt,u64 usage){ struct stat st; if(X.s<0||!d_screen(fmt,usage)||fstat(fd,&st))return; DMsg m; memset(&m,0,D_HEAD); m.type=D_FREE; m.seq=(u64)st.st_ino; d_send(X.s,m,D_HEAD,nullptr,0); }
struct BufSync { u64 flags; }; static void cpu_sync(int fd,bool end){ BufSync s={3ull|(end?4:0)}; ioctl(fd,_IOW('b',0,BufSync),&s); }
