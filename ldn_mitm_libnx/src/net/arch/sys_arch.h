#pragma once

typedef void *sys_sem_t;
typedef void *sys_mutex_t;
typedef void *sys_mbox_t;
typedef void *sys_thread_t;
typedef int   sys_prot_t;

#define SYS_MBOX_NULL   NULL
#define SYS_SEM_NULL    NULL

#define sys_sem_valid(sem)              ((sem) != NULL && *(sem) != NULL)
#define sys_sem_set_invalid(sem)        do { if ((sem) != NULL) { *(sem) = NULL; } } while (0)
#define sys_mutex_valid(mutex)          ((mutex) != NULL && *(mutex) != NULL)
#define sys_mutex_set_invalid(mutex)    do { if ((mutex) != NULL) { *(mutex) = NULL; } } while (0)
#define sys_mbox_valid(mbox)            ((mbox) != NULL && *(mbox) != NULL)
#define sys_mbox_set_invalid(mbox)      do { if ((mbox) != NULL) { *(mbox) = NULL; } } while (0)

#ifdef __cplusplus
extern "C" {
#endif
sys_sem_t *sys_arch_netconn_sem_get(void);
void sys_arch_netconn_sem_alloc(void);
void sys_arch_netconn_sem_free(void);
#ifdef __cplusplus
}
#endif
#define LWIP_NETCONN_THREAD_SEM_GET()   sys_arch_netconn_sem_get()
#define LWIP_NETCONN_THREAD_SEM_ALLOC() sys_arch_netconn_sem_alloc()
#define LWIP_NETCONN_THREAD_SEM_FREE()  sys_arch_netconn_sem_free()
