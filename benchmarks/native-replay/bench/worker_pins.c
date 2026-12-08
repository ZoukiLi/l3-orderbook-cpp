// Benchmark-only helper. The runner pins the calling parser thread with taskset.
// Each std::thread in either unmodified scheduling implementation gets its own CPU.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

typedef void *(*entry_t)(void *);
typedef int (*create_t)(pthread_t *,const pthread_attr_t *,entry_t,void *);
static int cores[CPU_SETSIZE], total;
static atomic_int launched, pinned;
struct start {entry_t entry; void *arg; int cpu;};

__attribute__((constructor)) static void read_cores(void) {
    const char *s=getenv("REPLAY_WORKER_CPUS");
    while (s && *s) {
        char *end;
        long n=strtol(s,&end,10);
        if (end==s || n<0 || n>=CPU_SETSIZE || total>=CPU_SETSIZE || (*end && *end!=',')) abort();
        cores[total++]=(int)n;
        s=*end ? end+1 : end;
    }
}
static void *start_pinned(void *arg) {
    struct start s=*(struct start *)arg;
    free(arg);
    cpu_set_t mask;
    CPU_ZERO(&mask); CPU_SET(s.cpu,&mask);
    if (pthread_setaffinity_np(pthread_self(),sizeof(mask),&mask) || sched_getcpu()!=s.cpu) abort();
    atomic_fetch_add(&pinned,1);
    return s.entry(s.arg);
}
int pthread_create(pthread_t *out,const pthread_attr_t *attr,entry_t entry,void *arg) {
    create_t real=(create_t)dlsym(RTLD_NEXT,"pthread_create");
    int i=atomic_fetch_add(&launched,1);
    if (i>=total || !real) abort();
    struct start *s=malloc(sizeof(*s));
    if (!s) return ENOMEM;
    *s=(struct start){entry,arg,cores[i]};
    int rc=real(out,attr,start_pinned,s);
    if (rc) free(s);
    return rc;
}
__attribute__((destructor)) static void verify_pins(void) {
    if (atomic_load(&pinned)!=total) abort();
    fprintf(stderr,"pinned-workers=%d\n",total);
}
