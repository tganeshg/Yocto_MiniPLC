/* Plays a driver on the Pi: tag_poke write <id> <word>... | fail <id> <reason>
 * Compiled together with libmdcu-pool by run_tags_api_test.py. */
#include <mdcu_pool.h>
#include <mdcu_tag.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int c, char **v)
{
    mdcu_tag_ref_t r;
    if (c < 4 || mdcu_pool_open() != 0 || mdcu_tag_find(v[2], &r) != 0) { perror("tag_poke"); return 2; }
    int rc;
    if (!strcmp(v[1], "write")) {
        static uint16_t w[2000];
        uint32_t n = 0;
        for (int i = 3; i < c && n < 2000; i++) w[n++] = (uint16_t)strtoul(v[i], NULL, 0);
        rc = mdcu_tag_write(&r, w, n);
    } else {
        rc = mdcu_tag_fail(&r, (mdcu_reason_t)atoi(v[3]));
    }
    if (rc) perror("tag_poke");
    return rc ? 1 : 0;
}
