#define _GNU_SOURCE
#include "plc_shm.h"

#include <fcntl.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifndef PLC_SHM_REAL_NAME
#define PLC_SHM_REAL_NAME PLC_SHM_NAME
#endif

plc_shm_t *plc_shm_open(bool create)
{
    int fd = shm_open(PLC_SHM_REAL_NAME, create ? O_RDWR | O_CREAT : O_RDWR, 0600);
    struct stat st;
    if (fd < 0) return NULL;
    if ((create && ftruncate(fd, sizeof(plc_shm_t)) != 0) || fstat(fd, &st) != 0 ||
        st.st_size < (off_t)sizeof(plc_shm_t)) { close(fd); return NULL; }
    plc_shm_t *s = mmap(NULL, sizeof(*s), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (s == MAP_FAILED) return NULL;
    if (create) {
        if (s->magic != PLC_SHM_MAGIC || s->size != sizeof(*s)) memset(s, 0, sizeof(*s));
        s->size = sizeof(*s);
        s->magic = PLC_SHM_MAGIC;
    } else if (s->magic != PLC_SHM_MAGIC || s->size != sizeof(*s)) {
        munmap(s, sizeof(*s));
        return NULL;
    }
    return s;
}

static void pause_us(long us)
{
    struct timespec t = { 0, us * 1000 };
    nanosleep(&t, NULL);
}

bool plc_shm_status(plc_shm_t *s, plc_status_t *out)
{
    for (int i = 0; i < 100; i++) {
        uint32_t a = atomic_load_explicit(&s->seq, memory_order_acquire);
        memcpy(out, &s->st, sizeof(*out));
        atomic_thread_fence(memory_order_acquire);
        if (!(a & 1) && a == atomic_load_explicit(&s->seq, memory_order_relaxed)) return true;
        pause_us(200);
    }
    return false;
}

uint32_t plc_shm_cells(plc_shm_t *s, const uint16_t *cells, plc_cell_t *out, unsigned n)
{
    uint32_t before = atomic_load(&s->snap_seq);
    atomic_fetch_add(&s->snap_req, 1);
    for (int i = 0; i < 300; i++) {
        uint32_t a = atomic_load_explicit(&s->snap_seq, memory_order_acquire);
        if (!(a & 1) && a != before) {
            uint32_t crc = s->snap_crc, have = s->snap_n;
            for (unsigned k = 0; k < n; k++)
                out[k] = cells[k] < have && cells[k] < PLC_MAX_CELLS ? s->snap[cells[k]] : (plc_cell_t){ .i = 0 };
            atomic_thread_fence(memory_order_acquire);
            if (a == atomic_load_explicit(&s->snap_seq, memory_order_relaxed)) return crc;
        }
        pause_us(1000);
    }
    return 0;
}
