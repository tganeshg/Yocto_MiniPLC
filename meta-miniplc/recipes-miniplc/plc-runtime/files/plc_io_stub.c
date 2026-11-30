/* For tests on a PC: two 32-bit words (inputs, outputs) in the file $PLC_IO_FILE. */
#define _GNU_SOURCE
#include "plc_io.h"

#include <fcntl.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

static volatile uint32_t *s_mem;

int plc_io_open(void)
{
    const char *p = getenv("PLC_IO_FILE");
    int fd = p ? open(p, O_RDWR | O_CREAT, 0600) : -1;
    if (fd < 0 || ftruncate(fd, 8) != 0) return -1;
    s_mem = mmap(NULL, 8, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (s_mem == MAP_FAILED) { s_mem = NULL; return -1; }
    s_mem[1] = 0;
    return 0;
}
int plc_io_read(uint32_t *di) { if (!s_mem) return -1; *di = s_mem[0]; return 0; }
int plc_io_write(uint32_t v)  { if (!s_mem) return -1; s_mem[1] = v; return 0; }
