#ifndef DARLING_EMULATION_OS_FAULT_WITH_PAYLOAD_H
#define DARLING_EMULATION_OS_FAULT_WITH_PAYLOAD_H

long sys_os_fault_with_payload(unsigned int reason_namespace, unsigned long long reason_code, void *payload, unsigned int payload_size, const char *reason_string, unsigned long long reason_flags);
void os_fault_with_payload_postfork_child(void);

#endif
