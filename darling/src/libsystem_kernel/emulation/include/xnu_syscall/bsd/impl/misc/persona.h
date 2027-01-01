#ifndef LINUX_PERSONA_H
#define LINUX_PERSONA_H

long sys_persona(unsigned int operation, unsigned int flags, void* info, unsigned int* id, unsigned long* idlen,
		char* path);

#endif // LINUX_PERSONA_H
