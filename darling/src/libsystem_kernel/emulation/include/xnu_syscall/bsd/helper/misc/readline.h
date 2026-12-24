#ifndef _READLINE_H
#define _READLINE_H

struct rdline_buffer
{
	// room for an smaps header and a MAXPATHLEN path; a longer line is cut and fills the buffer
	char buffer[1200];
	unsigned int usage, next;
};

void _readline_init(struct rdline_buffer* buf);
const char* _readline(int fd, struct rdline_buffer* buf);

#endif // _READLINE_H
