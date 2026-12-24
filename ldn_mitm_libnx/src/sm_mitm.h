#pragma once

#include <switch.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    u64 process_id;
    u64 program_id;
    u64 keys_held;
    u64 flags;
} LdnMitmProcessInfo;

Result ldn_sm_mitm_initialize(void);
void   ldn_sm_mitm_finalize(void);

Result ldn_sm_mitm_install(Handle *out_port, Handle *out_query, const char *name);
Result ldn_sm_mitm_uninstall(const char *name);

Result ldn_sm_mitm_clear_future(const char *name);

Result ldn_sm_mitm_acknowledge(Handle *out_forward, LdnMitmProcessInfo *out_info, const char *name);

#ifdef __cplusplus
}
#endif
